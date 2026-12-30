// PLUGIN tracks (freesp16 PR #16's SELECT PLUGIN; plan §10.2): view "plugin.select" (the usable CLAP instruments the
// scan found and the selected track's plug-in), command "plugin.scan" when the picker opens, and "plugin.select" (a =
// scene, b = track, c = index into the list, −1 = NONE) over domain/PluginState setTrackPlugin (one undo step; the
// plug-in it replaces has its live state recorded first, so undo brings back its turns).
#include "app/PluginHost.h"
#include "app/views/track/TrackShared.h"

#include "domain/PluginState.h"
#include "gui/core/PluginCategory.h"
#include "gui/core/PluginLabel.h"
#include "gui/popups/PluginSelectView.h"
#include "model/Project.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
using gui::popups::PluginChoice;

struct Part
{
    explicit Part(Shared& s) : sh(s) {}
    Shared& sh;

    struct Owned
    {
        std::string id, name, vendor, version, description;
        gui::PluginCategory category;
    };
    std::uint64_t generation = ~std::uint64_t {0};
    std::vector<Owned> owned;
    std::vector<PluginChoice> choices;
    gui::popups::PluginSelectView view;

    void rebuild(const PluginHost& host)
    {
        generation = host.scanGeneration();
        owned.clear();
        if (const auto* scanner = host.scanner())
            for (const auto& f : scanner->files())
            {
                if (! f.blocked.empty())
                    continue;
                for (const auto& p : f.plugins)
                {
                    if (! p.usable() || ! (p.info.instrument || p.notes))
                        continue;
                    if (std::any_of(owned.begin(), owned.end(), [&](const Owned& o) { return o.id == p.info.id; }))
                        continue; // the first binary that has it, as the scanner's plugin() lookup
                    owned.push_back({p.info.id, p.info.name.empty() ? p.info.id : p.info.name, p.info.vendor,
                                     p.info.version, gui::pluginDescription(p.info.id, p.info.description),
                                     gui::pluginCategory(p.info.id, p.info.features)});
                }
            }
        std::stable_sort(owned.begin(), owned.end(), [](const Owned& a, const Owned& b) {
            return gui::pluginBefore(a.id, a.name, b.id, b.name);
        });
        choices.clear();
        for (const auto& o : owned)
            choices.push_back({o.id, o.name, o.vendor, o.version, o.description, o.category});
    }

    const gui::popups::PluginSelectView* fill()
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        if (host->scanGeneration() != generation)
            rebuild(*host);
        view.plugins = choices;
        view.scanning = host->scanning();
        view.folder = host->installFolder();
        const auto& plugin = sh.project()
                                 .scenes[static_cast<std::size_t>(sh.scene())]
                                 .tracks[static_cast<std::size_t>(sh.track())]
                                 .plugin;
        view.current = -1;
        for (std::size_t i = 0; i < owned.size(); ++i)
            if (owned[i].id == plugin.id)
                view.current = static_cast<int>(i);
        const std::string_view name = view.current >= 0 ? owned[static_cast<std::size_t>(view.current)].name : plugin.name;
        view.currentName = gui::pluginName(plugin.id, name);
        return &view;
    }

    bool choose(const gui::UiCommand& c)
    {
        const int scene = c.a & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        if (c.c >= static_cast<int>(owned.size()))
            return false;
        const std::string id = c.c < 0 ? std::string {} : owned[static_cast<std::size_t>(c.c)].id;
        const auto& now = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        if (auto* host = sh.ctx.plugins; host != nullptr && now.plugin.id != id)
        {
            if (! id.empty())
                if (auto allowed = host->checkSelection(scene, ! now.plugin.id.empty()); ! allowed)
                {
                    sh.toast(allowed.error().message);
                    return false;
                }
            host->keepTrackState(scene, track); // the one leaving: its turns go into the step undo brings back
        }
        const std::string name = c.c < 0 ? std::string {} : owned[static_cast<std::size_t>(c.c)].name;
        const auto* given = sh.ctx.plugins != nullptr ? sh.ctx.plugins->padMap(scene, track) : nullptr;
        if (! domain::plugins::setTrackPlugin(sh.bus(), scene, track, id, name, given))
            return false;
        if (sh.ctx.plugins != nullptr && ! id.empty())
            sh.ctx.plugins->trackPluginChosen(scene, track);
        return true;
    }
};
} // namespace

void registerPlugins(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<Part>(sh);
    r.addView("plugin.select", [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("plugin.scan", [part](const gui::UiCommand&) {
        auto* host = part->sh.ctx.plugins;
        if (host == nullptr)
            return false;
        host->requestScan();
        return true;
    });
    r.addCommand("plugin.select", [part](const gui::UiCommand& c) { return part->choose(c); });
}
} // namespace app::track
