#include "app/FxPresetSource.h"

#include "base/FxSlot.h"
#include "domain/FxEdits.h"
#include "domain/FxPresets.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"
#include "model/Project.h"

#include <utility>

namespace app
{
namespace
{
using Kind = gui::PresetKind;

// The card's caption for an effect family (the effects' names, short enough for the context bar).
std::string_view titleOf(model::EffectType type, std::string_view family) noexcept
{
    struct T
    {
        std::string_view family, title;
    };
    static constexpr T titles[] = {
        {"chorus", "CHORUS"},         {"flanger", "FLANGER"},      {"phaser", "PHASER"},
        {"eq2", "2 BAND EQ"},         {"filter", "FILTER"},        {"delay", "DELAY"},
        {"reverb", "REVERB"},         {"lofi", "LO-FI"},           {"distortion", "DISTORTION"},
        {"compressor", "COMPRESSOR"}, {"ducker", "DUCKER"},        {"vpitch", "VINTAGE PITCH"},
        {"imager", "IMAGER"},         {"freqshift", "FREQ SHIFT"}, {"resonator", "RESONATOR"},
        {"pingpong", "PING PONG DELAY"},
    };
    for (const auto& t : titles)
        if (t.family == family)
            return t.title;
    const auto* effect = fx::EffectRegistry::builtin().find(engine::fxbank::effectIdOf(type));
    return effect != nullptr ? effect->name : family;
}

std::string_view chipOf(int slot) noexcept
{
    const auto kind = base::effectScope(static_cast<base::FxSlot>(slot));
    switch (kind)
    {
        case base::FxScope::Send: return "SEND";
        case base::FxScope::Master: return "MST";
        default: return {};
    }
}

model::PresetOrigin originOf(Kind k) noexcept
{
    return k == Kind::User ? model::PresetOrigin::User
                           : (k == Kind::Factory ? model::PresetOrigin::Factory : model::PresetOrigin::Init);
}
} // namespace

FxPresetSource::FxPresetSource(edit::CommandBus& bus, presets::Root folder, int slot, WhereFn where,
                               gui::PresetSource* plugin)
    : bus_(bus), files_(std::move(folder), std::string(domain::kFxPresetIdMember), presets::PresetFiles::Folder::Plain),
      slot_(slot), where_(std::move(where)), plugin_(plugin)
{
}

gui::PresetSource* FxPresetSource::plugin() const
{
    int scene = 0, track = 0;
    if (where_)
        where_(scene, track);
    const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene, track);
    return s.type == model::EffectType::Plugin ? plugin_ : nullptr;
}

bool FxPresetSource::info(gui::PresetInfo& out) const
{
    int scene = 0, track = 0;
    if (where_)
        where_(scene, track);
    const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene, track);
    if (s.type == model::EffectType::Plugin)
    {
        if (plugin_ == nullptr || ! plugin_->info(out))
            return false;
        out.chip = std::string(chipOf(slot_));
        return true;
    }
    const auto family = domain::fxPresetFamily(s.type);
    if (family.empty() || s.type == model::EffectType::Off)
        return false;
    out.target = std::string(titleOf(s.type, family));
    out.chip = std::string(chipOf(slot_));
    if (s.preset.origin == model::PresetOrigin::None || s.preset.name.empty())
    {
        // Named nothing yet (a fresh effect): INIT, modified once it leaves its defaults.
        out.name = "INIT";
        out.origin = Kind::Init;
        out.modified = ! domain::fxAtDefaults(s, slot_, track);
        return true;
    }
    out.name = s.preset.name;
    out.origin = s.preset.origin == model::PresetOrigin::User   ? Kind::User
                 : s.preset.origin == model::PresetOrigin::Init ? Kind::Init
                                                                : Kind::Factory;
    out.modified = domain::fxPresetModified(s, slot_);
    return true;
}

bool FxPresetSource::list(std::vector<gui::PresetItem>& out, std::uint64_t& token)
{
    out.clear();
    entries_.clear();
    ++token_;
    project_ = bus_.generation();
    pluginList_ = false;
    if (auto* p = plugin(); p != nullptr)
    {
        pluginList_ = true;
        if (! p->list(out, pluginToken_))
            return false;
        token = token_;
        return true;
    }
    if (where_)
        where_(scene_, track_);
    const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene_, track_);
    family_ = std::string(domain::fxPresetFamily(s.type));
    if (family_.empty() || s.type == model::EffectType::Off)
        return false;
    for (auto& preset : files_.listed(family_))
        entries_.push_back({Kind::User, std::move(preset.name), {}, std::move(preset.file)});
    for (const auto& f : domain::fxFactoryPresets(family_))
        entries_.push_back({Kind::Factory, std::string(f.name), std::string(f.payload)});
    entries_.push_back({Kind::Init, "INIT", {}});
    const auto& mark = s.preset;
    for (const auto& e : entries_)
    {
        bool current = e.kind == Kind::Init && (mark.origin == model::PresetOrigin::None || mark.name.empty());
        if (mark.origin != model::PresetOrigin::None && ! mark.name.empty())
            current = e.kind == Kind::User ? mark.origin == model::PresetOrigin::User &&
                                                 presets::PresetFiles::sameName(mark.name, e.name)
                                           : mark.origin == originOf(e.kind) && mark.name == e.name;
        out.push_back({e.name, e.kind, current, e.file});
    }
    token = token_;
    return true;
}

bool FxPresetSource::bound(std::uint64_t token, std::string& message) const
{
    if (token != token_ || project_ != bus_.generation())
    {
        message = "Effect selection changed";
        return false;
    }
    if (pluginList_)
        return true; // the plug-in source also checks the listed instance
    int scene = 0, track = 0;
    if (where_)
        where_(scene, track);
    const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene, track);
    const bool trackSlot = base::effectScope(static_cast<base::FxSlot>(slot_)) == base::FxScope::Track;
    if (scene != scene_ || (trackSlot && track != track_) || domain::fxPresetFamily(s.type) != family_)
    {
        message = "Effect selection changed";
        return false;
    }
    return true;
}

std::string FxPresetSource::validateName(std::string_view utf8) const
{
    if (auto* p = plugin(); p != nullptr)
        return p->validateName(utf8);
    return presets::PresetFiles::nameError(utf8);
}

bool FxPresetSource::savesInPlace(std::uint64_t token, const std::string& name)
{
    std::string message;
    if (! bound(token, message))
        return false;
    if (pluginList_)
        return plugin_->savesInPlace(pluginToken_, name);
    return check_.same(files_, family_, name, [&] {
        const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene_, track_);
        const auto payload = files_.read(family_, name);
        if (! payload || s.preset.origin != model::PresetOrigin::User ||
            ! presets::PresetFiles::sameName(s.preset.name, name))
            return false;
        // As loading it now would give it: an older version's payload can name fewer settings.
        const auto loaded = domain::withFxPreset(s, payload.value(), slot_, track_, false);
        return s.preset.snapshot == payload.value() ||
               (loaded && s.preset.snapshot == domain::fxPresetPayload(loaded.value(), slot_));
    });
}

FxPresetSource::Saved FxPresetSource::save(std::uint64_t token, const std::string& name, bool replace,
                                           std::string& message)
{
    if (! bound(token, message))
        return Saved::Failed;
    if (pluginList_)
        return plugin_->save(pluginToken_, name, replace, message);
    if (! files_.usable())
    {
        message = files_.missing();
        if (message.empty())
            message = "No data drive to save presets on";
        return Saved::Failed;
    }
    const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene_, track_);
    auto r = files_.save(family_, name, domain::fxPresetPayload(s, slot_), replace, check_.take());
    if (! r)
    {
        message = r.error().message;
        return Saved::Failed;
    }
    if (! r.value())
    {
        check_.ask(files_, family_, name);
        return Saved::Exists;
    }
    // The slot names the preset now, as the file keeps its name (a save over another case keeps that name).
    std::string kept = name;
    for (auto& n : files_.names(family_))
        if (presets::PresetFiles::sameName(n, name))
            kept = std::move(n);
    domain::markFxPreset(bus_, slot_, scene_, track_, kept, model::PresetOrigin::User);
    return Saved::Done;
}

bool FxPresetSource::load(std::uint64_t token, std::size_t index, std::string& message)
{
    if (! bound(token, message))
        return false;
    if (pluginList_)
        return plugin_->load(pluginToken_, index, message);
    if (index >= entries_.size())
    {
        message = "Effect selection changed";
        return false;
    }
    const auto& e = entries_[index];
    switch (e.kind)
    {
    case Kind::Init:
        domain::initFxPreset(bus_, slot_, scene_, track_);
        return true;
    case Kind::Factory:
        domain::loadFxPreset(bus_, slot_, scene_, track_, e.payload, e.name, model::PresetOrigin::Factory, &message);
        return message.empty();
    case Kind::User:
    {
        auto payload = files_.read(family_, e.name);
        if (! payload)
        {
            message = payload.error().message;
            return false;
        }
        domain::loadFxPreset(bus_, slot_, scene_, track_, payload.value(), e.name, model::PresetOrigin::User, &message);
        return message.empty();
    }
    }
    return false;
}

bool FxPresetSource::remove(std::uint64_t token, std::size_t index, std::string& message)
{
    if (! bound(token, message))
        return false;
    if (pluginList_)
        return plugin_->remove(pluginToken_, index, message);
    if (index >= entries_.size() || entries_[index].kind != Kind::User)
    {
        message = "Only your own presets can be deleted";
        return false;
    }
    auto r = files_.remove(family_, entries_[index].name, entries_[index].file);
    if (! r)
        message = r.error().message;
    return r.ok();
}

FxPresetSource::Saved FxPresetSource::rename(std::uint64_t token, std::size_t index, const std::string& to,
                                             std::string& message)
{
    if (! bound(token, message))
        return Saved::Failed;
    if (pluginList_)
        return plugin_->rename(pluginToken_, index, to, message);
    if (index >= entries_.size() || entries_[index].kind != Kind::User)
    {
        message = "Only your own presets can be renamed";
        return Saved::Failed;
    }
    if (auto why = presets::PresetFiles::nameError(to); ! why.empty())
    {
        message = why;
        return Saved::Failed;
    }
    const std::string from = entries_[index].name;
    auto r = files_.rename(family_, from, to, entries_[index].file);
    if (! r)
    {
        message = r.error().message;
        return Saved::Failed;
    }
    if (! r.value())
        return Saved::Exists;
    // The selected slot follows a rename of its preset in one undo step.
    const auto& s = domain::fxSlotOf(bus_.project(), slot_, scene_, track_);
    if (s.preset.origin == model::PresetOrigin::User && presets::PresetFiles::sameName(s.preset.name, from))
    {
        // The settings it holds stay what they are: a modified slot stays modified.
        auto next = s;
        next.preset.name = to;
        domain::commitFxSlot(bus_, slot_, scene_, track_, std::move(next), "RENAME PRESET");
    }
    return Saved::Done;
}
} // namespace app
