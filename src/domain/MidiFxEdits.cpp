// MIDI FX edits (ported from tristantinus's SP-16 APP, its own design): see MidiFxEdits.h.
#include "domain/MidiFxEdits.h"

#include "domain/ModelSlots.h"
#include "edit/SetValue.h"
#include "model/Project.h"
#include "params/MidiFx.h"

#include <array>

namespace domain::midifx
{
namespace
{
namespace fxp = params::midifx;
using W = edit::StructuralChange;
using OffRow = std::array<bool, base::kTracks>;

bool inRange(int scene, int track, int slot) noexcept
{
    return scene >= 0 && scene < base::kScenes && track >= 0 && track < base::kTracks && slot >= 0 &&
           slot < model::kMidiFxSlots;
}

template <int S>
model::MidiFxSlot& slotAt(model::Project& p, const W& w) noexcept
{
    return slots::trackOf(p, w).midiFx[S];
}

edit::ExchangeSlot<model::MidiFxSlot> slotValue(int scene, int track, int slot) noexcept
{
    constexpr std::array access {&slotAt<0>, &slotAt<1>, &slotAt<2>};
    static_assert(access.size() == model::kMidiFxSlots);
    return {access[static_cast<std::size_t>(slot)], slots::trackChange(edit::Structure::MidiFx, scene, track)};
}

edit::ExchangeSlot<OffRow> patternOffValue(int scene, int pattern) noexcept
{
    return {[](model::Project& p, const W& w) noexcept -> OffRow& {
                return slots::sceneOf(p, w).patterns[static_cast<std::size_t>(w.pattern.value() & (base::kPatterns - 1))]
                    .midiFxOff;
            },
            {edit::Structure::Pattern, base::Scope::ofScene(base::SceneIndex {scene & (base::kScenes - 1)}),
             base::PatternIndex {pattern & (base::kPatterns - 1)}}};
}

const model::MidiFxSlot& current(const model::Project& p, int scene, int track, int slot) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)]
        .midiFx[static_cast<std::size_t>(slot)];
}

std::unique_ptr<edit::Command> put(int scene, int track, int slot, const model::MidiFxSlot& next, edit::Coalesce c,
                                   std::string_view label = "MIDI FX", std::uint64_t subkey = 0)
{
    return edit::makeSetValue(label, slotValue(scene, track, slot), next, c, subkey);
}
} // namespace

bool takesMidiFx(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1 || t == model::TrackType::Plugin;
}

std::unique_ptr<edit::Command> setType(const model::Project& p, int scene, int track, int slot, int type)
{
    if (! inRange(scene, track, slot) || type < 0 || type > fxp::kTypes)
        return nullptr;
    const auto& now = current(p, scene, track, slot);
    if (now.type == type)
        return nullptr;
    model::MidiFxSlot next;
    next.type = type;
    next.values = fxp::defaults(static_cast<fxp::Type>(type));
    next.unknown = now.unknown;
    return put(scene, track, slot, next, edit::Coalesce::No);
}

std::unique_ptr<edit::Command> setValue(const model::Project& p, int scene, int track, int slot, int k, int value)
{
    if (! inRange(scene, track, slot))
        return nullptr;
    const auto& now = current(p, scene, track, slot);
    const auto* d = fxp::def(now.type);
    if (d == nullptr || k < 0 || k >= d->count)
        return nullptr;
    const int v = fxp::clampValue(d->type, k, value);
    if (now.values[static_cast<std::size_t>(k)] == v)
        return nullptr;
    auto next = now;
    next.values[static_cast<std::size_t>(k)] = v;
    if (d->type == fxp::Type::Grid)
    {
        const auto start = static_cast<std::size_t>(fxp::clampValue(d->type, 0, next.values[0]) - 1) * 4;
        if (k != 0)
            next.groove[start + static_cast<std::size_t>(k - 1)] = v;
        else
            for (std::size_t i = 0; i < 4; ++i)
                next.values[1 + i] = next.groove[start + i];
    }
    const auto name = d->values[static_cast<std::size_t>(k)].name;
    return put(scene, track, slot, next, edit::Coalesce::Yes, name.empty() ? std::string_view("MIDI FX") : name,
               static_cast<std::uint64_t>(k) + 1);
}

std::unique_ptr<edit::Command> setBypass(const model::Project& p, int scene, int track, int slot, bool bypass)
{
    if (! inRange(scene, track, slot))
        return nullptr;
    const auto& now = current(p, scene, track, slot);
    if (now.bypass == bypass || now.type == 0)
        return nullptr;
    auto next = now;
    next.bypass = bypass;
    return put(scene, track, slot, next, edit::Coalesce::No);
}

std::unique_ptr<edit::Command> setPatternOff(const model::Project& p, int scene, int pattern, int track, bool off)
{
    if (scene < 0 || scene >= base::kScenes || pattern < 0 || pattern >= base::kPatterns || track < 0 ||
        track >= base::kTracks)
        return nullptr;
    auto row = p.scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(pattern)].midiFxOff;
    if (row[static_cast<std::size_t>(track)] == off)
        return nullptr;
    row[static_cast<std::size_t>(track)] = off;
    return edit::makeSetValue("MIDI FX OFF", patternOffValue(scene, pattern), row, edit::Coalesce::No);
}
} // namespace domain::midifx
