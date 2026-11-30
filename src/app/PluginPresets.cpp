#include "app/PluginPresets.h"

#include "base/Log.h"

#include <algorithm>

namespace app
{
namespace
{
using plugin::clap::Instance;
using Kind = PluginPresets::Entry::Kind;

base::Result<std::unique_ptr<Instance>> freshCopy(const Instance& live)
{
    const auto& info = live.info();
    return Instance::create(live.registry(), info.path, info.id, live.role(), live.hostInfo());
}
} // namespace

std::vector<PluginPresets::Entry> PluginPresets::entries(PresetSlot& slot) const
{
    std::vector<Entry> out;
    auto* live = slot.instance();
    if (live == nullptr)
        return out;
    const auto& info = live->info();
    for (auto& name : users_.names(info.id))
    {
        Entry e;
        e.kind = Kind::User;
        e.name = std::move(name);
        out.push_back(std::move(e));
    }
    bool factory = false;
    if (live->canLoadPresets())
    {
        auto index = plugin::clap::BundledPresets::index(live->registry(), info.path, info.id);
        if (! index)
            APP_LOG_WARN("plugin", "%s: presets: %s", info.id.c_str(), index.error().message.c_str());
        else
            for (const auto& p : index.value().presets())
            {
                // A preset inside the plug-in needs its load key; each one once (PR #16).
                if (p.inPlugin() && p.loadKey.empty())
                    continue;
                Entry e;
                e.kind = Kind::Factory;
                e.name = p.name.empty() ? p.loadKey : p.name;
                e.ref = plugin::clap::presetRef(p);
                e.preset = p;
                if (std::none_of(out.begin(), out.end(), [&](const Entry& x) { return x.ref == e.ref; }))
                {
                    out.push_back(std::move(e));
                    factory = true;
                }
            }
    }
    if (! factory && ! live->params().empty())
    {
        Entry e;
        e.kind = Kind::Init;
        e.name = std::string(kInitName);
        out.push_back(std::move(e));
    }
    return out;
}

base::Result<bool> PluginPresets::save(PresetSlot& slot, const std::string& name, bool replace) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    auto* live = slot.instance();
    if (live == nullptr)
        return R::failure("No plug-in is loaded");
    if (! replace && users_.exists(live->info().id, name))
        return false; // asked before the state is taken (save() checks again under the folder's lock)
    auto state = live->saveSettledState();
    if (! state)
        return state.error();
    return users_.save(live->info().id, name, state.value(), replace, live->hasNativeState());
}

base::Result<void> PluginPresets::load(PresetSlot& slot, const Entry& entry) const
{
    using R = base::Result<void>;
    auto* live = slot.instance();
    if (live == nullptr)
        return R::failure("No plug-in is loaded");
    plugin::clap::UserPresets::State userState;
    if (entry.kind == Kind::User)
    {
        auto st = users_.read(live->info().id, entry.name);
        if (! st)
            return st.error();
        userState = std::move(st.value());
    }
    auto fresh = freshCopy(*live);
    if (! fresh)
        return fresh.error();
    auto& f = *fresh.value();
    std::vector<std::byte> after;
    std::string ref;
    switch (entry.kind)
    {
        case Kind::User:
        {
            const bool parameters = userState.format == plugin::clap::UserPresets::State::Format::Parameters;
            auto loaded = parameters ? f.loadParamsState(userState.bytes) : f.loadNativeState(userState.bytes);
            if (! loaded)
                return loaded;
            if (parameters && f.hasNativeState())
            {
                // Project state and redo use the current plug-in's save format.
                auto converted = f.saveState();
                if (! converted)
                    return converted.error();
                after = std::move(converted.value());
            }
            else
                after = std::move(userState.bytes);
            break;
        }
        case Kind::Factory:
            if (auto r = plugin::clap::BundledPresets::load(f, entry.preset); ! r)
                return r;
            ref = entry.ref;
            break;
        case Kind::Init: break; // a new instance is at its parameters' defaults
    }
    if (entry.kind != Kind::User)
        if (auto st = f.saveState(); st) // inactive: nothing queued
            after = std::move(st.value());
    // What undo brings back: the live state with every edit still queued in it (none: a plug-in that cannot save
    // its state; undo then gives the state the project named).
    std::vector<std::byte> before;
    if (auto st = live->saveSettledState(); st)
        before = std::move(st.value());
    return slot.commit(std::move(before), std::move(fresh.value()), std::move(after), std::move(ref),
                       entry.kind == Kind::Init ? "INIT PRESET" : "LOAD PRESET");
}
// ---- PresetSource ----
PresetSlot* PresetSource::bound(std::uint64_t token, std::string& message)
{
    auto* live = bound_ != nullptr && token == token_ ? bound_->instance() : nullptr;
    if (live == nullptr || live->info().id != pluginId_)
    {
        message = "Plugin selection changed";
        return nullptr;
    }
    return bound_.get();
}

bool PresetSource::list(std::vector<gui::screens::PluginPresetItem>& out, std::uint64_t& token)
{
    using Item = gui::screens::PluginPresetItem;
    out.clear();
    ++token_;
    entries_.clear();
    pluginId_.clear();
    bound_ = slot_ ? slot_() : nullptr;
    auto* live = bound_ != nullptr ? bound_->instance() : nullptr;
    if (live == nullptr)
        return false;
    pluginId_ = live->info().id;
    entries_ = library_.entries(*bound_);
    const std::string current = bound_->presetRef();
    for (const auto& e : entries_)
        out.push_back({e.name,
                       e.kind == Kind::User      ? Item::Kind::User
                       : e.kind == Kind::Factory ? Item::Kind::Factory
                                                 : Item::Kind::Init,
                       e.kind == Kind::Factory && ! current.empty() && e.ref == current});
    token = token_;
    return true;
}

PresetSource::Saved PresetSource::save(std::uint64_t token, const std::string& name, bool replace, std::string& message)
{
    auto* slot = bound(token, message);
    if (slot == nullptr)
        return Saved::Failed;
    auto r = library_.save(*slot, name, replace);
    if (! r)
    {
        message = r.error().message;
        return Saved::Failed;
    }
    return r.value() ? Saved::Done : Saved::Exists;
}

bool PresetSource::load(std::uint64_t token, std::size_t index, std::string& message)
{
    auto* slot = bound(token, message);
    if (slot == nullptr)
        return false;
    if (index >= entries_.size())
    {
        message = "Plugin selection changed";
        return false;
    }
    auto r = library_.load(*slot, entries_[index]);
    if (! r)
        message = r.error().message;
    return r.ok();
}
} // namespace app
