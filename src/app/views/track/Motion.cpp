// MOTION (motion/Commands.md): view "motion" — the selected track's lock slots with the parameter each drives now
// (track slots by their catalogue parameter, FX1 / FX2 slots by the effect the slot holds), which slots and steps hold
// locks in the current pattern, the lanes added with ADD PARAMETER — and the commands motion.clearStep, motion.clear,
// motion.confirmClearAll, motion.addLane over domain/StepEdits. Points themselves are step locks written through the
// ParamSource (the catalogue's and the FX key layer's setLock).
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"
#include "base/FxSlot.h"

#include "domain/FxEdits.h"
#include "domain/SceneOps.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/motion/MotionView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <cstdio>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

struct MotionPart
{
    explicit MotionPart(Shared& s) : sh(s)
    {
        for (int i = 0; i < params::kParamCount; ++i)
        {
            const auto& p = params::spec(static_cast<params::ParamId>(i));
            if (p.lockSlot)
                bySlot[static_cast<std::size_t>(*p.lockSlot)] = &p;
        }
    }
    Shared& sh;
    std::array<const params::ParamSpec*, model::kLockSlotCount> bySlot {};
    std::vector<gui::screens::MotionSlot> slots;
    gui::screens::MotionView view;
    // ADD PARAMETER lanes without a point yet, per (scene, pattern, track) they were added on (slots 0–63, 64–127).
    std::uint64_t added = 0, addedHi = 0;
    int addedAt = -1;

    int where() const noexcept { return (sh.scene() * base::kPatterns + sh.pattern()) * base::kTracks + sh.track(); }

    void setAdded(int slot, bool on) noexcept
    {
        constexpr int kWord = gui::screens::MotionView::kSlotBits / 2;
        auto& word = slot < kWord ? added : addedHi;
        const auto bit = std::uint64_t {1} << (slot % kWord);
        word = on ? (word | bit) : (word & ~bit);
    }

    const gui::screens::MotionView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        slots.clear();
        view.lanes = domain::lockedSlots(pat, t, &view.stepsMask, &view.lanesHi);
        const bool midi = midiType(track.type);
        const bool grain = track.playback.stretch == model::StretchMode::Grain;
        const bool wave = track.playback.stretch == model::StretchMode::Wave;
        for (int s = 0; s < model::kLockSlotCount; ++s)
        {
            if (const int unit = model::fxLockUnit(static_cast<model::LockSlot>(s)); unit >= 0)
            {
                if (midi || sh.fx == nullptr)
                    continue;
                const auto& fx = track.insertFx[static_cast<std::size_t>(unit)];
                const auto effect = engine::fxbank::effectIdOf(fx.type);
                if (effect.empty())
                    continue;
                const auto slot = base::insertFxSlot(unit);
                const int knob = s - static_cast<int>(model::fxLockSlot(unit, 0));
                const auto key = sh.fx->keyOfKnob(static_cast<int>(slot), effect, knob, fx.sync);
                if (! key.empty())
                    slots.push_back({s, key, base::effectSlotTab(slot)});
                continue;
            }
            const auto* spec = bySlot[static_cast<std::size_t>(s)];
            if (spec == nullptr)
                continue;
            const bool midiKey = spec->key.substr(0, 5) == "midi.";
            const bool chordNote = s >= static_cast<int>(model::LockSlot::Note2) &&
                                   s <= static_cast<int>(model::LockSlot::Note4);
            if (midiKey != midi || (chordNote && track.type == model::TrackType::As1))
                continue;
            if (spec->group == "GRAIN" && ! grain && ! view.lane(s)) // the GRAIN knobs: on GRAIN tracks (or recorded)
                continue;
            if (spec->group == "WAVE" && ! wave && ! view.lane(s)) // the WAVE knobs: on WAVE tracks (or recorded)
                continue;
            slots.push_back({s, spec->key, spec->group});
        }
        view.length = pat.length;
        if (addedAt != where())
            added = 0, addedHi = 0, addedAt = where();
        added &= ~view.lanes; // a lane with a point is a recorded lane
        addedHi &= ~view.lanesHi;
        view.added = added;
        view.addedHi = addedHi;
        view.slots = slots;
        view.playStep = sh.playStep(pat.length);
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    void clearAll(int track)
    {
        const auto w = at(track);
        domain::clearAllLocks(sh.bus(), w);
        if (w.track == sh.track())
            added = 0, addedHi = 0;
    }

    bool recordedLanes(int t)
    {
        auto* host = sh.ctx.host;
        if (host == nullptr)
            return false;
        const int scene = sh.scene(), pattern = sh.pattern();
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
        struct Entry
        {
            std::string key, label;
            bool enabled;
        };
        auto entries = std::make_shared<std::vector<Entry>>();
        for (const auto& lane : tr.motion)
        {
            if (lane.pattern != pattern)
                continue;
            std::string label = lane.param;
            if (const auto* spec = params::find(lane.param))
            {
                const int unit = params::fxParamUnit(spec->id);
                label = unit < 0 ? std::string(spec->label)
                                 : std::string(base::effectSlotTab(base::insertFxSlot(unit))) + " KNOB " +
                                       std::to_string(static_cast<int>(spec->id) - static_cast<int>(params::fxParamId(unit, 0)) + 1);
            }
            label += "  ·  " + std::to_string(lane.points.size()) + " points  ·  " + (lane.enabled ? "ON" : "OFF");
            entries->push_back({lane.param, std::move(label), lane.enabled});
        }
        if (entries->empty())
        {
            sh.toast("No recorded lanes in this pattern");
            return true;
        }
        gui::ListRequest list;
        list.title = "RECORDED MOTION";
        for (std::size_t i = 0; i < entries->size(); ++i)
        {
            const auto& e = (*entries)[i];
            list.items.push_back({e.label, {}, {}, static_cast<int>(i)});
        }
        const auto generation = sh.bus().generation();
        list.onChoose = [this, host, entries, scene, pattern, t, generation](int, const gui::ListItem& item) {
            const auto& lane = (*entries)[static_cast<std::size_t>(item.value)];
            gui::ListRequest options;
            options.title = "MOTION LANE";
            options.items = {{lane.enabled ? "DISABLE" : "ENABLE", {}, {}, 0}, {"CLEAR LANE", {}, {}, 1}};
            options.onChoose = [this, scene, pattern, t, key = lane.key, generation](int, const gui::ListItem& action) {
                if (sh.bus().generation() != generation)
                    return;
                sh.bus().execute(domain::scenes::setMotionLane(sh.project(), scene, pattern, t, key, action.value == 1));
                recordedLanes(t);
            };
            host->showList(std::move(options));
        };
        host->showList(std::move(list));
        return true;
    }
};
} // namespace

void registerMotion(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<MotionPart>(sh);
    r.addView("motion", [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("motion.recordedLanes", [part](const gui::UiCommand& c) {
        return part->recordedLanes(c.a & (base::kTracks - 1));
    });
    r.addCommand("motion.clearStep", [part](const gui::UiCommand& c) {
        return domain::clearLocks(part->sh.bus(), part->at(c.a), c.b, c.c) > 0;
    });
    r.addCommand("motion.clear", [part](const gui::UiCommand& c) {
        domain::clearLocks(part->sh.bus(), part->at(c.a), c.b);
        if (c.b >= 0 && c.b < model::kLockSlotCount)
            part->setAdded(c.b, false);
        return true;
    });
    r.addCommand("motion.addLane", [part](const gui::UiCommand& c) {
        if (c.b < 0 || c.b >= model::kLockSlotCount)
            return false;
        part->fill(); // the lane list of the current selection
        part->setAdded(c.b, true);
        return true;
    });
    r.addCommand("motion.confirmClearAll", [part](const gui::UiCommand& c) {
        const int track = c.a & (base::kTracks - 1);
        if (part->sh.ctx.host == nullptr)
        {
            part->clearAll(track);
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR ALL MOTION";
        char line[96];
        std::snprintf(line, sizeof line, "Clear the motion of %d parameter%s on track %d, this pattern?", c.b,
                      c.b == 1 ? "" : "s", track + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0;
        m.onResult = [part, track](int button) {
            if (button == 1)
                part->clearAll(track);
        };
        part->sh.ctx.host->showMessage(std::move(m));
        return true;
    });
}
} // namespace app::track
