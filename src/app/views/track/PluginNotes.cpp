#include "app/views/track/PluginNotes.h"

#include "app/views/track/PluginParam.h"
#include "edit/ChangeSet.h"
#include "gui/core/PluginLabel.h"
#include "model/Project.h"

#include <algorithm>
#include <utility>

namespace app::track
{
namespace
{
std::string_view nameOf(const plugin::clap::Instance& plugin) noexcept
{
    return gui::pluginName(plugin.info().id, plugin.info().name);
}
} // namespace

plugin::clap::Instance* PluginNotes::plugin(int scene, int track, plugin::clap::OwnSequencer& own)
{
    auto* live = livePlugin(sh_.ctx, scene, track, -1);
    if (live == nullptr)
        return nullptr;
    const void* list = live->params().data();
    if (list != seen_ || seenId_ != live->info().id)
    {
        own_ = plugin::clap::ownSequencer(*live);
        seen_ = list;
        seenId_ = live->info().id;
    }
    own = own_;
    return own.found() ? live : nullptr;
}

std::string_view PluginNotes::playsItself()
{
    plugin::clap::OwnSequencer own;
    const auto* live = plugin(sh_.scene(), sh_.track(), own);
    return live != nullptr && live->value(own.param) == own.pattern ? nameOf(*live) : std::string_view{};
}

bool PluginNotes::playNotes(int scene, int track)
{
    plugin::clap::OwnSequencer own;
    auto* live = plugin(scene, track, own);
    if (live == nullptr || live->value(own.param) != own.pattern || ! live->setValue(own.param, own.notes))
        return false;
    handed_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)] = live->info().id;
    sh_.toast(std::string(nameOf(*live)) + " plays the generated notes");
    return true;
}

void PluginNotes::changed(const edit::ChangeSet& c)
{
    if (c.touches(edit::Structure::Project))
        for (auto& scene : handed_)
            scene.fill({});
    for (const auto& x : c.exchanges())
    {
        auto& scene = handed_[static_cast<std::size_t>(x.scene.value())];
        std::swap(scene[static_cast<std::size_t>(x.a.value())], scene[static_cast<std::size_t>(x.b.value())]);
    }
    for (const auto& p : c.params())
    {
        if (p.id != params::ParamId::SeqGenOn || ! p.scope.isTrack())
            continue;
        const int s = p.scope.scene.value(), t = p.scope.track.value();
        const auto& scene = sh_.project().scenes[static_cast<std::size_t>(s)];
        const auto ti = static_cast<std::size_t>(t);
        if (scene.tracks[ti].seq.gen.enabled)
        {
            playNotes(s, t);
            continue;
        }
        auto& handed = handed_[static_cast<std::size_t>(s)][ti];
        if (handed.empty())
            continue;
        plugin::clap::OwnSequencer own;
        auto* live = plugin(s, t, own);
        const bool steps = std::ranges::any_of(
            scene.patterns, [ti](const model::Pattern& pattern)
            { return std::ranges::any_of(pattern.cells[ti], [](const auto& cell) { return ! cell.empty(); }); });
        // It plays the steps now. UNDO can still take them away, and then its own pattern is owed.
        if (steps && live != nullptr && live->info().id == handed)
            continue;
        if (live != nullptr && live->info().id == handed && live->value(own.param) == own.notes &&
            live->setValue(own.param, own.pattern))
            sh_.toast(std::string(nameOf(*live)) + " plays its own pattern again");
        handed.clear();
    }
}
} // namespace app::track
