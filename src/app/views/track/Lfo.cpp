// LFO (lfo/Commands.md, gui/screens/lfo/LfoView.h; v1 ui/screens/lfo/Targets): view "lfo.targets" — the DESTINATION
// list of the selected track generated from the catalogue's LFO targets: NONE, then PLAYBACK,
// AMP ENV, FX1 / FX2 (only the knobs of the effect now in that insert, named by it: "FX1 TIME", FX-083), MIXER, then
// any other group in catalogue order; step targets are shared by all track types. A destination whose FX knob is
// not in its slot any more is stale (LFO-013). The command lfo.setDestination writes the model's destination key
// (model::Lfo::destination; the scene image resolves it to the ParamId the engine modulates), one undo step —
// consecutive turns of column 4 coalesce.
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"
#include "base/FxSlot.h"

#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include <algorithm>
#include "edit/SetValue.h"
#include "engine/fx/FxModel.h"
#include "gui/screens/lfo/LfoView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
using Route = base::TrackModRoute;
constexpr int kFxUnits = base::kInsertsPerTrack;
// MIDI and AS-1 share the sequencer routes with audio tracks. Their second slot has only these choices.
constexpr std::array<gui::screens::LfoTarget, 3> kStepTargets {{
    {"NONE", -1},
    {"STEP PROB", static_cast<int>(params::ParamId::SeqProbability)},
    {"STEP MUTE", static_cast<int>(params::ParamId::TrackMute)},
}};
constexpr std::array<std::string_view, 3> kFirstGroups {"PLAYBACK", "AMP ENV", "AMP ENVELOPE"};
constexpr std::string_view kRouteNames[] = {"LFO DESTINATION", "LFO DESTINATION 2", "ENV DEST", "AT DEST"};
static_assert(model::kTrackModDestinations.size() == static_cast<std::size_t>(Route::Count));

bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

bool mixerOrFx(const params::ParamSpec& spec) noexcept
{
    return spec.group == "MIXER" || spec.group == "FX";
}

int fxParamOf(int unit, int k) noexcept
{
    return static_cast<int>(params::fxParamId(unit, k));
}

// The stable insert address and knob k of an FX ParamId; false for another parameter.
bool fxKnobOf(int id, int& unit, int& k) noexcept
{
    for (unit = 0; unit < kFxUnits; ++unit)
    {
        k = id - fxParamOf(unit, 0);
        if (k >= 0 && k < base::kKnobs)
            return true;
    }
    return false;
}

struct LfoPart
{
    explicit LfoPart(Shared& s) : sh(s) {}
    Shared& sh;
    std::vector<gui::screens::LfoTarget> targets;
    std::vector<gui::screens::LfoTarget> sampleModTargets;
    std::vector<gui::screens::LfoTarget> mixerFxTargets;
    std::vector<std::string> names; // the FX rows' names (stable until the next rebuild)
    std::array<gui::screens::LfoTargetsView, model::kTrackModDestinations.size()> views;
    std::array<std::string, model::kTrackModDestinations.size()> shown;
    std::uint64_t builtFor = ~0ull;

    std::uint64_t keyOf(const model::Track& t) const noexcept
    {
        // Target labels depend on the track's type and devices. Leave space for six effect types and sync bits.
        static_assert(8 + 9 * kFxUnits + 2 <= 64);
        std::uint64_t k = static_cast<std::uint64_t>(t.type);
        for (const auto& fx : t.insertFx)
            k = k << 9 | (static_cast<std::uint64_t>(fx.type) << 1) | (fx.sync ? 1u : 0u);
        k = k << 1 | (t.playback.stretch == model::StretchMode::Grain ? 1u : 0u); // the GRAIN knobs' rows
        return k << 1 | (t.playback.stretch == model::StretchMode::Wave ? 1u : 0u);  // the WAVE knobs' rows
    }

    std::string_view fxKey(const model::Track& t, int unit, int k) const
    {
        if (sh.fx == nullptr)
            return {};
        const auto& fx = t.insertFx[static_cast<std::size_t>(unit)];
        const auto effect = engine::fxbank::effectIdOf(fx.type);
        return effect.empty() ? std::string_view {} : sh.fx->keyOfKnob(static_cast<int>(base::insertFxSlot(unit)), effect, k, fx.sync);
    }

    void build(const model::Track& t)
    {
        targets.clear();
        names.clear();
        names.reserve(kFxUnits * base::kKnobs); // the rows keep views into it
        targets.push_back({"NONE", -1});
        const bool midi = midiType(t.type);
        auto addGroup = [&](auto&& pick) {
            for (int i = 0; i < params::kParamCount; ++i)
            {
                const auto& p = params::spec(static_cast<params::ParamId>(i));
                if (! p.has(params::kLfoTarget) || params::isStepLfoTarget(p.id) ||
                    p.key.starts_with("midi.") != midi || ! pick(p))
                    continue;
                if (params::isSampleRegionLfoTarget(p.id) && t.type != model::TrackType::Sample)
                    continue;
                if (p.group == "GRAIN" && t.playback.stretch != model::StretchMode::Grain)
                    continue; // the GRAIN knobs: on GRAIN tracks
                if (p.group == "WAVE" && t.playback.stretch != model::StretchMode::Wave)
                    continue; // the WAVE knobs: on WAVE tracks
                int unit = 0, k = 0;
                if (fxKnobOf(i, unit, k))
                    continue; // FX rows come by slot
                targets.push_back({p.shortLabel.empty() ? p.label : p.shortLabel, i});
            }
        };
        auto first = [](const params::ParamSpec& p) {
            for (const auto g : kFirstGroups)
                if (p.group == g)
                    return true;
            return false;
        };
        for (const auto g : kFirstGroups)
            addGroup([g](const params::ParamSpec& p) { return p.group == g; });
        if (! midi)
            for (int unit = 0; unit < kFxUnits; ++unit)
                for (int k = 0; k < base::kKnobs; ++k)
                {
                    const auto key = fxKey(t, unit, k);
                    const auto* spec = key.empty() ? nullptr : sh.fx->spec(key);
                    if (spec == nullptr)
                        continue;
                    names.push_back(std::string(base::effectSlotTab(base::insertFxSlot(unit))) + " " + std::string(spec->label));
                    targets.push_back({names.back(), fxParamOf(unit, k)});
                }
        addGroup([](const params::ParamSpec& p) { return p.group == "MIXER"; });
        addGroup([&](const params::ParamSpec& p) { return ! first(p) && p.group != "MIXER"; });
        sampleModTargets.clear();
        mixerFxTargets.clear();
        if (t.type == model::TrackType::Sample)
        {
            for (const auto& target : targets)
                if (target.id < 0 || ! params::isSampleRegionLfoTarget(static_cast<params::ParamId>(target.id)))
                    sampleModTargets.push_back(target);
        }
        else if (! midi)
        {
            for (const auto& target : targets)
                if (target.id < 0 || mixerOrFx(params::spec(static_cast<params::ParamId>(target.id))))
                    mixerFxTargets.push_back(target);
        }
        targets.insert(targets.end(), kStepTargets.begin() + 1, kStepTargets.end());
    }

    const gui::screens::LfoTargetsView* fill(Route route)
    {
        const auto& t = sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(sh.track())];
        if (const auto k = keyOf(t); k != builtFor)
        {
            build(t);
            builtFor = k;
        }
        const auto slot = static_cast<std::size_t>(route);
        auto& view = views[slot];
        view = {};
        view.targets = targets;
        view.midi = midiType(t.type);
        if (route == Route::LfoSecond && view.midi)
            view.targets = kStepTargets;
        else if (route == Route::Envelope || route == Route::Aftertouch)
        {
            if (view.midi)
                view.targets = view.targets.first(1);
            else if (t.type == model::TrackType::Sample)
                view.targets = sampleModTargets;
            else
                view.targets = mixerFxTargets;
        }
        const auto& dest = t.lfo.*model::kTrackModDestinations[slot];
        if (dest.empty())
            return &view;
        view.none = false;
        const auto* spec = params::find(dest);
        const int id = spec != nullptr ? static_cast<int>(spec->id) : -1;
        for (std::size_t i = 0; i < view.targets.size(); ++i)
            if (id >= 0 && view.targets[i].id == id)
            {
                view.current = static_cast<int>(i);
                view.name = view.targets[i].name;
                return &view;
            }
        // Not in the list: an FX knob whose effect left its slot (LFO-013), or a target of another track type.
        view.stale = true;
        int unit = 0, k = 0;
        if (spec != nullptr && fxKnobOf(id, unit, k))
            shown[slot] = std::string(base::effectSlotTab(base::insertFxSlot(unit))) + " P" + std::to_string(k + 1);
        else
            shown[slot] = spec != nullptr ? std::string(spec->shortLabel) : dest;
        view.name = shown[slot];
        return &view;
    }
};
} // namespace

void registerLfo(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<LfoPart>(sh);
    r.addView("lfo.targets", [part] { return static_cast<const void*>(part->fill(Route::Lfo)); });
    r.addView("lfo.targets2", [part] { return static_cast<const void*>(part->fill(Route::LfoSecond)); });
    r.addView("lfo.envelopeTargets", [part] { return static_cast<const void*>(part->fill(Route::Envelope)); });
    r.addView("lfo.aftertouchTargets", [part] { return static_cast<const void*>(part->fill(Route::Aftertouch)); });
    r.addCommand("lfo.setDestination", [part](const gui::UiCommand& c) {
        const int scene = part->sh.scene(), track = c.a & (base::kTracks - 1);
        if (c.b >= params::kParamCount || c.c < 0 || c.c >= static_cast<int>(Route::Count))
            return false;
        const auto route = static_cast<Route>(c.c);
        const auto slot = static_cast<std::size_t>(route);
        const auto& current = part->sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto& dest = current.lfo.*model::kTrackModDestinations[slot];
        const auto* spec = c.b < 0 ? nullptr : &params::spec(static_cast<params::ParamId>(c.b));
        if (spec != nullptr)
        {
            if (! spec->has(params::kLfoTarget))
                return false;
            if (params::isSampleRegionLfoTarget(spec->id) &&
                (current.type != model::TrackType::Sample || (route != Route::Lfo && route != Route::LfoSecond)))
                return false;
            if (params::isStepLfoTarget(spec->id))
            {
                if (route != Route::Lfo && route != Route::LfoSecond)
                    return false;
            }
            else if (route != Route::Lfo && (midiType(current.type) || spec->key.starts_with("midi.")))
                return false;
        }
        if (spec != nullptr && (route == Route::Envelope || route == Route::Aftertouch) &&
            current.type != model::TrackType::Sample && ! mixerOrFx(*spec))
            return false;
        const auto key = spec == nullptr ? std::string_view {} : spec->key;
        if (key == dest)
            return false;
        auto next = current.lfo;
        next.*model::kTrackModDestinations[slot] = key;
        next.mutedRoutes &= ~(1 << slot);
        if (slot == 0)
            next.via = -1;
        if (slot == 1)
            next.via2 = -1;
        part->sh.bus().execute(edit::makeSetValue(kRouteNames[slot], domain::modRouting(scene, track),
                                                 std::move(next), edit::Coalesce::Yes, slot));
        return true;
    });
}
} // namespace app::track
