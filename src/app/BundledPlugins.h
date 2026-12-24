// The plug-ins that come with DriftOS. They live in the stick's shared Plugins folder like any other (sp16plugins SPEC
// 2.1), but a ZIP with a Plugins folder in it is not safe to drag onto a stick: Finder's Replace would delete the
// user's own plug-ins. So they come in plug-ins-to-install in DriftOS's own folder (app/PackagedFile.h), and DriftOS moves
// them to Plugins before it looks for plug-ins. It never loads one from there.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace app
{
struct PluginInstall
{
    std::vector<std::string> installed; // new in Plugins
    std::vector<std::string> updated;   // took the place of an unchanged copy from an earlier ZIP
    std::vector<std::string> kept;      // left out, because Plugins has a copy of the user's own
    std::vector<std::string> cut;       // left out, because the file in Plugins is only a part of a plug-in
    std::vector<std::string> damaged;   // not copied to the stick completely
    std::vector<std::string> waiting;   // could not be moved. The next start tries again
    bool incomplete = false;            // the list of plug-ins is not complete, so none was moved
    int error = 0;                      // the errno behind `waiting`
};

// Moves the plug-ins that wait in `package`/plug-ins-to-install to `shared`/Plugins. Nothing waits there
// after the first start, so later starts cost one look. A file in Plugins is replaced only when its content is that of a
// version an earlier ZIP brought, wherever in Plugins the user moved it, or a cut-off copy of the new one. The replaced
// version goes to `replaced`, where the next update of that plug-in takes its place. Any other file is the user's and
// stays, and the bundled plug-in is then left out. On one mount the moves are renames: they need no free space, and one
// that a pulled stick interrupts is finished at the next start.
PluginInstall installBundledPlugins(const std::filesystem::path& package, const std::filesystem::path& shared,
                                    const std::filesystem::path& replaced);

// What to tell the user, one line each. Empty when there is nothing for them to do.
std::vector<std::string> pluginInstallNotice(const PluginInstall& result);
} // namespace app
