// COPY SAMPLES INTO PROJECT for what plug-ins play: a save, and a DriftOS package, also take the WAVs of Foundry's drums,
// and Palette's SoundFont, or its SFZ instrument with all the files that it names. (plugin/clap/NamedFiles.h: where they
// are in a project, and how the plug-ins get them.)
//
// The project's own copy counts from then on. Only a file that the player picked since the last save replaces it. An SFZ
// instrument and its files go together: when one of them cannot be copied, none of them is, and the project keeps what it
// had.
//
// As with samples (ProjectSamples.h), only what a track or an effect of any scene uses is copied, and nothing here fails a
// save: Collected says what is missing or has no room, and those files stay where they are.
#pragma once

#include "model/Project.h"
#include "plugin/clap/NamedFiles.h"
#include "services/store/Bundle.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace domain::pluginFiles
{
// `f` with each plug-in that a track or an effect of any scene uses (model::PluginInstrument or model::PluginFx).
template <typename F>
void eachPlugin(const model::Project& project, F&& f)
{
    const auto effect = [&f](const model::EffectSlot& slot) {
        if (slot.type == model::EffectType::Plugin && ! slot.plugin.id.empty())
            f(slot.plugin);
    };
    for (const auto& scene : project.scenes)
    {
        for (const auto& track : scene.tracks)
        {
            if (track.type == model::TrackType::Plugin && ! track.plugin.id.empty())
                f(track.plugin);
            for (const auto& slot : track.insertFx)
                effect(slot);
        }
        effect(scene.sendFx);
        for (const auto& slot : scene.sendFxExtra)
            effect(slot);
        effect(scene.masterFx);
        for (const auto& slot : scene.masterFxExtra)
            effect(slot);
    }
}

// What a save copies from, taken on the UI thread.
struct Sources
{
    std::map<std::string, std::filesystem::path> shared {}; // by plug-in id: the folder that its files' names begin in
    plugin::clap::ProjectFiles::AllPicked picked {};
    bool all = true; // false: only the files that the player picked in the place of the project's copies
};

struct Played
{
    // The files that the project's plug-ins play, by the paths that their copies have in a bundle.
    std::map<std::filesystem::path, std::filesystem::path> files;
    std::vector<std::string> missing; // names of those that are nowhere
    std::vector<std::string> older;   // of those that the player picked and that have gone since: the project's copies play
};
// `states`: the files with the plug-ins' settings (app/PluginHost::companions). `bundle`: the project's own ({}: none).
Played played(const model::Project&, const services::store::Folder& states, const Sources&,
              const std::filesystem::path& bundle);

struct Collected
{
    std::vector<std::string> missing; // names of files that are nowhere, or cannot be read
    std::vector<std::string> older;   // names of those that the player picked and that could not replace the project's copies
    int noRoom = 0;                   // how many others the disk has no room for (an instrument with its files is one)
    std::set<std::string> done;       // by their names in the states: the project has these as they are where they come from
};
// Copies into `staging`, the bundle that a save is building. `kept`: the bundle whose files it carries over ({}: none; what
// is there already is in `staging`). On the thread that saves, at its pace. Once `stop` is true no more is copied, but for
// what the player picked in the place of the project's copies: only DriftOS knows that, while it runs. That goes on for
// `grace`, half of what POWER waits for a save (app/StandbyHandoff.h).
Collected collect(const model::Project&, const services::store::Folder& states, const Sources&,
                  const std::filesystem::path& staging, const std::filesystem::path& kept,
                  const std::atomic<bool>* stop = nullptr, std::chrono::seconds grace = std::chrono::seconds(120));
} // namespace domain::pluginFiles
