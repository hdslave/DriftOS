// AUTOMATION (motion/Commands.md): view "motion" — the selected track's lock slots with the parameter each drives now
// (track slots by their catalogue parameter, FX1 / FX2 slots by the effect the slot holds), which slots and steps hold
// locks in the current pattern, the lanes added with ADD PARAMETER — and the commands motion.clearStep, motion.clear,
// motion.confirmClearAll, motion.addLane over domain/StepEdits. Points themselves are step locks written through the
// ParamSource (the catalogue's and the FX key layer's setLock).
// MOTION (ported from tristantinus's SP-16 APP, its own design): view "motion.lanes" — the MOTION RECORD lanes
// of the selected track in the current pattern with the line the playback plays — and motion.lanes.toggle,
// motion.lanes.clear, motion.open (an M badge's tap) and motion.recordedLanes over domain/SceneOps.
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"
#include "base/FxSlot.h"

#include "domain/FxEdits.h"
#include "domain/NoteSteps.h"
#include "domain/SceneOps.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "engine/mod/MotionPlayer.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/ampenvelope/Mode2000Controls.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/screens/motion/MotionLanesView.h"
#include "gui/screens/motion/MotionView.h"
#include "model/PluginMotion.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
bool noteData(int slot) noexcept
{
    return slot >= 0 && slot < model::kLockSlotCount && domain::stepNoteLock(static_cast<model::LockSlot>(slot));
}

bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

int lockSlotOfParam(std::string_view key) noexcept
{
    const auto* spec = params::find(key);
    if (spec == nullptr)
        return -1;
    if (spec->lockSlot)
        return static_cast<int>(*spec->lockSlot);
    if (const int unit = params::fxParamUnit(spec->id); unit >= 0)
    {
        const int knob = static_cast<int>(spec->id) - static_cast<int>(params::fxParamId(unit, 0));
        if (knob >= 0 && knob < base::kKnobs)
            return static_cast<int>(model::fxLockSlot(unit, knob));
    }
    return -1;
}

void setSlotBit(std::uint64_t& lo, std::uint64_t& hi, int slot) noexcept
{
    constexpr int kWord = gui::screens::MotionView::kSlotBits / 2;
    if (slot < 0 || slot >= gui::screens::MotionView::kSlotBits)
        return;
    (slot < kWord ? lo : hi) |= std::uint64_t {1} << (slot % kWord);
}

struct MotionPart final : gui::screens::ClipSource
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
        view.length = sh.playedSteps(pat.length);
        view.lanes = domain::lockedSlots(pat, t, nullptr, &view.lanesHi, sh.maxSteps());
        view.recordedSteps.reset();
        view.recordedSlots = 0;
        view.recordedSlotsHi = 0;
        view.recordedLanes = 0;
        for (const auto& lane : track.motion)
        {
            if (lane.pattern != sh.pattern() || lane.points.empty())
                continue;
            const int slot = lockSlotOfParam(lane.param);
            if (noteData(slot))
                continue;
            if (slot >= 0 && slot < gui::screens::MotionView::kSlotBits)
                setSlotBit(view.recordedSlots, view.recordedSlotsHi, slot);
            else
                ++view.recordedLanes;
            if (lane.enabled)
                for (const auto& point : lane.points)
                    if (std::isfinite(point.position) && point.position >= 0.0 && point.position < view.length)
                        view.recordedSteps[static_cast<int>(point.position)] = true;
        }
        const bool midi = midiType(track.type);
        const bool midiControls = midi || track.type == model::TrackType::Plugin;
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
            if (noteData(s) || (midiKey ? ! midiControls : midi))
                continue;
            if (spec->group == "GRAIN" && ! grain && ! view.lane(s) && ! view.isRecorded(s)) // GRAIN knobs: on GRAIN tracks (or recorded)
                continue;
            if (spec->group == "WAVE" && ! wave && ! view.lane(s) && ! view.isRecorded(s)) // WAVE knobs: on WAVE tracks (or recorded)
                continue;
            slots.push_back({s, spec->key, spec->group});
        }
        // Count only the step locks that have a lane, and only steps inside the playing range.
        std::uint64_t visible = 0, visibleHi = 0;
        for (const auto& slot : slots)
            setSlotBit(visible, visibleHi, slot.slot);
        view.lanes &= visible;
        view.lanesHi &= visibleHi;
        view.stepsMask.reset();
        view.pluginLanes = 0;
        for (const auto& c : pat.pluginClips)
            if (c.track == t)
            {
                ++view.pluginLanes;
                for (const auto& point : c.points)
                    if (point.step >= 0 && point.step < view.length)
                        view.stepsMask[point.step] = true;
            }
        for (const auto& lock : pat.locks)
            if (lock.track == static_cast<unsigned>(t) && lock.step < view.length &&
                view.lane(static_cast<int>(lock.slot)))
                view.stepsMask[lock.step] = true;
        view.recordedLanes += std::popcount(view.recordedSlots & ~view.lanes) +
                              std::popcount(view.recordedSlotsHi & ~view.lanesHi);

        if (addedAt != where())
            added = 0, addedHi = 0, addedAt = where();
        // A take and a step-lock row can target the same knob. Only the first lock completes ADD PARAMETER.
        added &= ~view.lanes;
        addedHi &= ~view.lanesHi;
        view.added = added;
        view.addedHi = addedHi;
        view.slots = slots;
        view.playStep = sh.playStep(view.length);
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    void clearParameter(int track, int slot, int recordedLane)
    {
        const auto w = at(track);
        std::unique_ptr<edit::Command> clearRecorded;
        if (slot >= 0 && slot < model::kLockSlotCount)
        {
            for (const auto& lane : lanesOf(w.track))
                if (lane.pattern == w.pattern && lockSlotOfParam(lane.param) == slot)
                {
                    clearRecorded = domain::scenes::setMotionLane(sh.project(), w.scene, w.pattern, w.track, lane.param, true);
                    break;
                }
        }
        else if (const auto* l = laneAt(w.track, recordedLane); slot == -1 && l != nullptr && l->pattern == w.pattern)
            clearRecorded = domain::scenes::setMotionLane(sh.project(), w.scene, w.pattern, w.track, l->param, true);

        const bool group = slot >= 0 && clearRecorded != nullptr && ! sh.bus().inGroup();
        if (group)
            sh.bus().beginGroup("CLEAR MOTION");
        if (slot >= 0 && slot < model::kLockSlotCount)
        {
            domain::clearLocks(sh.bus(), w, slot);
            setAdded(slot, false);
        }
        if (clearRecorded)
            sh.bus().execute(std::move(clearRecorded));
        if (group)
            sh.bus().endGroup();
    }

    void clearAll(int track)
    {
        const auto w = at(track);
        auto clearRecorded = domain::scenes::clearMotionLanes(sh.project(), w.scene, w.pattern, w.track);
        const bool group = clearRecorded != nullptr && ! sh.bus().inGroup();
        if (group)
            sh.bus().beginGroup("CLEAR ALL MOTION");
        domain::clearAllLocks(sh.bus(), w);
        if (clearRecorded)
            sh.bus().execute(std::move(clearRecorded));
        if (group)
            sh.bus().endGroup();
        if (w.track == sh.track())
            added = 0, addedHi = 0;
    }

    // MOTION: the rows of the selected track's lanes in the current pattern, rebuilt at each read (a few lanes
    // of at most 128 steps; message thread).
    static constexpr int kBuckets = 8; // curve samples per step
    std::vector<std::string> laneNames;
    std::vector<float> curves;
    std::vector<engine::mod::MotionPoint> scratch;
    std::vector<gui::screens::MotionLaneRow> laneRows;
    gui::screens::MotionLanesView lanesView;
    int focusLane = -1;
    std::uint32_t focusRequest = 0;

    // A plug-in parameter's lane by its own name, an insert's behind its slot ("FX2 CUTOFF"); with the plug-in's name
    // while the track holds another one there: the lane is kept, and plays when it is back.
    static std::string pluginLaneName(const model::Track& track, const model::MotionLane& lane,
                                      const model::pluginmotion::Address& at)
    {
        std::string out;
        if (at.insert >= 0)
            out.append(base::effectSlotTab(base::insertFxSlot(at.insert))).append(" ");
        out += lane.name.empty() ? std::string(at.parameter) : lane.name;
        const auto* fx = at.insert >= 0 ? &track.insertFx[static_cast<std::size_t>(at.insert)] : nullptr;
        const bool there = fx == nullptr ? track.type == model::TrackType::Plugin && track.plugin.id == at.plugin
                                         : fx->type == model::EffectType::Plugin && fx->plugin.id == at.plugin;
        if (! there)
            out.append(" (").append(lane.device.empty() ? at.plugin : std::string_view(lane.device)).append(")");
        return out;
    }

    static std::string laneName(const model::Track& track, const model::MotionLane& lane)
    {
        const std::string_view key = lane.param;
        if (const auto plugin = model::pluginmotion::parse(key))
            return pluginLaneName(track, lane, *plugin);
        std::array<char, 24> out {};
        const auto* spec = params::find(key);
        if (spec == nullptr)
            std::snprintf(out.data(), out.size(), "%.*s", static_cast<int>(key.size()), key.data());
        else if (const int unit = params::fxParamUnit(spec->id); unit >= 0)
        {
            const auto tab = base::effectSlotTab(base::insertFxSlot(unit));
            std::snprintf(out.data(), out.size(), "%.*s KNOB %d", static_cast<int>(tab.size()), tab.data(),
                          static_cast<int>(spec->id) - static_cast<int>(params::fxParamId(unit, 0)) + 1);
        }
        else if (key.size() == 11 && key.substr(0, 7) == "midi.cc") // midi.ccN.pM: its bank and row
            std::snprintf(out.data(), out.size(), "CC%c P%c", key[7], key[10]);
        else
            std::snprintf(out.data(), out.size(), "%.*s", static_cast<int>(spec->label.size()), spec->label.data());
        return out.data();
    }

    const gui::screens::MotionLanesView* fillLanes()
    {
        const auto& p = sh.project();
        const int sceneIx = sh.scene(), patternIx = sh.pattern(), t = sh.track();
        const auto& scene = p.scenes[static_cast<std::size_t>(sceneIx)];
        const int length = std::clamp(sh.playedSteps(scene.patterns[static_cast<std::size_t>(patternIx)].length),
                                      base::kMinPatternSteps, base::kStepsPerPattern);
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto& lanes = track.motion;
        const bool mode2000 = p.settings.mode2000 && track.type == model::TrackType::Sample;
        const std::size_t samples = static_cast<std::size_t>(length * kBuckets + 1);
        laneRows.clear();
        laneNames.resize(lanes.size());
        curves.assign(lanes.size() * samples, 0.0f);
        for (std::size_t i = 0; i < lanes.size(); ++i)
        {
            const auto& lane = lanes[i];
            const int slot = lockSlotOfParam(lane.param);
            if (lane.pattern != patternIx || noteData(slot))
                continue;
            laneNames[i] = laneName(track, lane);
            gui::screens::MotionLaneRow row;
            row.lane = static_cast<int>(i);
            const auto* column = mode2000 ? gui::screens::amp2000::column(lane.param, nullptr) : nullptr;
            row.name = column ? column->label : std::string_view(laneNames[i]);
            row.on = lane.enabled;
            row.recording = sh.ctx.motionMoving && sh.ctx.motionMoving(sceneIx, patternIx, t, lane.param);
            row.points = static_cast<int>(lane.points.size());
            row.lockSlot = slot;
            // The playback's own line (engine::mod::buildMotion's normalising and order, its value between points).
            const auto* spec = params::find(lane.param);
            const bool plugin = model::pluginmotion::parse(lane.param) && lane.low < lane.high;
            if ((spec != nullptr || plugin) && ! lane.points.empty())
            {
                const auto range = plugin ? model::pluginmotion::targetOf(lane) : model::pluginmotion::Target {};
                const auto norm = [&](double v) {
                    return spec != nullptr ? spec->normalised(spec->clamp(v))
                                           : (range.clamp(v) - range.low) / (range.high - range.low);
                };
                scratch.clear();
                for (const auto& point : lane.points)
                    if (std::isfinite(point.position) && std::isfinite(point.value))
                        scratch.push_back({static_cast<float>(point.position), static_cast<float>(norm(point.value))});
                std::stable_sort(scratch.begin(), scratch.end(),
                                 [](const auto& a, const auto& b) { return a.step < b.step; });
                engine::mod::MotionLaneData data;
                data.stepped = spec == nullptr ? lane.stepped
                                               : spec->type == params::ParamType::Enum || spec->type == params::ParamType::Bool;
                data.points = scratch;
                float* curve = curves.data() + i * samples;
                for (std::size_t k = 0; k < samples; ++k)
                    curve[k] = plugin ? engine::mod::pluginMotionAt(data.points, data.stepped, static_cast<double>(k) / kBuckets)
                                      : engine::mod::motionValueAt(data, static_cast<double>(k) / kBuckets);
                // Recorded motion is normalised to the original catalogue range. Map the display
                // after interpolation, just as the voice reads the value at the current position.
                if (column == &gui::screens::amp2000::kDecayMode || column == &gui::screens::amp2000::kTune)
                    for (std::size_t k = 0; k < samples; ++k)
                    {
                        const float v = static_cast<float>(spec->fromNormalised(static_cast<double>(curve[k])));
                        curve[k] = column == &gui::screens::amp2000::kDecayMode
                            ? (std::round(v) >= 128 ? 1.0f : 0.0f) : column->normalised(column->step(v, 0, false));
                    }
                row.curve = {curve, samples};
            }
            laneRows.push_back(row);
        }
        lanesView.clips = this;
        lanesView.track = t;
        lanesView.length = length;
        lanesView.rows = laneRows;
        float fraction = 0;
        const int step = sh.patternStep(length, &fraction);
        lanesView.playStep = step > 0 ? static_cast<float>(step - 1) + fraction : -1.0f;
        lanesView.focusLane = focusLane;
        lanesView.focusRequest = focusRequest;
        return &lanesView;
    }

    // The lane at `lane` of track `t` in the current scene (null: gone).
    const std::vector<model::MotionLane>& lanesOf(int t) const noexcept
    {
        return sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(t)].motion;
    }
    const model::MotionLane* laneAt(int t, int lane) const noexcept
    {
        const auto& lanes = lanesOf(t);
        return lane >= 0 && lane < static_cast<int>(lanes.size()) ? &lanes[static_cast<std::size_t>(lane)] : nullptr;
    }

    // The grid edits the recorded take directly. Its line retains the playback engine's sub-step resolution.
    int count() const override { return static_cast<int>(laneRows.size()); }
    gui::screens::ClipRow row(int index) const override
    {
        gui::screens::ClipRow r;
        if (index < 0 || index >= count())
            return r;
        const auto& source = laneRows[static_cast<std::size_t>(index)];
        const auto* lane = laneAt(sh.track(), source.lane);
        if (! lane || lane->pattern != sh.pattern())
            return r;
        r.name = source.name;
        r.device = "MOTION";
        r.group = lane->device;
        r.enabled = source.on;
        r.recording = source.recording;
        r.available = ! source.curve.empty();
        r.curve = source.curve;
        if (const auto plugin = model::pluginmotion::parse(lane->param))
            r.insert = plugin->insert;
        for (const auto& point : lane->points)
        {
            if (! (point.position >= 0 && point.position < lanesView.length))
            {
                ++r.outside;
                continue;
            }
            const auto step = static_cast<unsigned>(point.position);
            if (r.available && r.points[step].value < 0)
            {
                r.points[step].value = r.curve[step * kBuckets];
                ++r.count;
            }
        }
        return r;
    }
    void edit(int index, int step, Action action, int amount, unsigned stroke) const override
    {
        if (index < 0 || index >= count() || step < 0 || step >= lanesView.length)
            return;
        const auto& source = laneRows[static_cast<std::size_t>(index)];
        const auto* lane = laneAt(sh.track(), source.lane);
        if (! lane || lane->pattern != sh.pattern())
            return;
        if (action == Details)
        {
            if (sh.ctx.host)
            {
                gui::MessageRequest info;
                info.title = "MOTION CLIP";
                info.lines.emplace_back(source.name);
                info.lines.push_back(std::to_string(source.points) + " recorded points");
                info.lines.emplace_back("Editing a step replaces its recorded points.");
                info.buttons = {{"CLOSE", gui::ButtonStyle::Plain}};
                sh.ctx.host->showMessage(std::move(info));
            }
            return;
        }
        if (action == Delete)
        {
            clearLanes(sh.track(), sh.ctx.state()->shift ? -1 : source.lane);
            return;
        }
        if (action == Toggle)
        {
            toggleLane(sh.track(), source.lane);
            return;
        }
        if (action != Draw && action != Turn && action != Clear)
            return;
        if (source.recording || source.curve.empty())
            return;
        std::optional<double> value;
        if (action != Clear)
        {
            const double current = static_cast<double>(source.curve[static_cast<std::size_t>(step * kBuckets)]);
            const double normal = std::clamp(amount, 0, 1000) / 1000.0;
            const bool fine = sh.ctx.state()->shift;
            if (const auto* spec = params::find(lane->param))
            {
                const auto* column = sh.project().settings.mode2000 &&
                    sh.project().scenes[static_cast<unsigned>(sh.scene())].tracks[static_cast<unsigned>(sh.track())].type ==
                        model::TrackType::Sample ? gui::screens::amp2000::column(lane->param, nullptr) : nullptr;
                if (column)
                {
                    const auto v = static_cast<float>(action == Draw ? normal : current);
                    if (column == &gui::screens::amp2000::kDecayMode && action == Draw)
                        value = v >= 0.5f ? column->maxValue : column->minValue;
                    else
                        value = column->step(column->minValue + (column->maxValue - column->minValue) * v,
                                             action == Draw ? 0 : amount, fine);
                }
                else
                    value = action == Draw ? spec->fromNormalised(normal)
                                           : spec->step(spec->fromNormalised(current), amount, fine);
            }
            else if (model::pluginmotion::parse(lane->param) && lane->low < lane->high)
            {
                const double span = lane->high - lane->low;
                const double increment = lane->stepped ? 1 : span / (fine ? 1000 : 100);
                value = action == Draw ? lane->low + span * normal : lane->low + span * current + amount * increment;
            }
            else
                return;
        }
        const auto gesture = stroke ? (std::uint64_t{1} << 63) | stroke :
                             action == Turn ? static_cast<std::uint64_t>(step + 1) : 0;
        sh.bus().execute(domain::scenes::editMotionStep(sh.project(), sh.scene(), sh.pattern(), sh.track(),
                                                        lane->param, step, value, gesture));
    }

    bool toggleLane(int t, int lane) const
    {
        const auto* l = laneAt(t, lane);
        return l != nullptr && sh.bus().execute(domain::scenes::setMotionLane(sh.project(), sh.scene(), l->pattern, t,
                                                                                l->param, false));
    }

    // CLEAR (lane >= 0) or CLEAR ALL (lane < 0: the track's every lane in the current pattern), after asking.
    bool clearLanes(int t, int lane) const
    {
        const int scene = sh.scene();
        std::string key;
        int pattern = sh.pattern();
        std::string what;
        if (lane >= 0)
        {
            const auto* l = laneAt(t, lane);
            if (l == nullptr)
                return false;
            key = l->param;
            pattern = l->pattern;
            const auto name = laneName(
                sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)], *l);
            what = "the recorded motion of " + name;
        }
        else
        {
            const auto& lanes = lanesOf(t);
            const auto n = std::count_if(lanes.begin(), lanes.end(), [&](const auto& l) { return l.pattern == pattern; });
            if (n == 0)
                return false;
            what = std::to_string(n) + " recorded lane" + (n == 1 ? "" : "s");
        }
        auto run = [this, scene, pattern, t, key] {
            sh.bus().execute(key.empty() ? domain::scenes::clearMotionLanes(sh.project(), scene, pattern, t)
                                         : domain::scenes::setMotionLane(sh.project(), scene, pattern, t, key, true));
        };
        auto* host = sh.ctx.host;
        if (host == nullptr)
        {
            run();
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR RECORDED MOTION";
        m.lines.push_back("Clear " + what + " on track " + std::to_string(t + 1) + ", this pattern?");
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0;
        const auto generation = sh.bus().generation();
        m.onResult = [this, run, generation](int button) {
            if (button == 1 && sh.bus().generation() == generation) // not another project meanwhile
                run();
        };
        host->showMessage(std::move(m));
        return true;
    }

    // Open AUTOMATION on the badge's track and recorded clip (-1 = the first take).
    bool openLanes(int t, int lane)
    {
        focusLane = lane;
        ++focusRequest;
        auto* host = sh.ctx.host;
        if (host == nullptr)
            return true;
        if (t != sh.track())
            host->selectTrack(t + 1);
        return host->open("track.motion");
    }
};
} // namespace

void registerMotion(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<MotionPart>(sh);
    r.addView("motion", [part] { return static_cast<const void*>(part->fill()); });
    r.addView("motion.lanes", [part] { return static_cast<const void*>(part->fillLanes()); });
    r.addCommand("motion.recordedLanes", [part](const gui::UiCommand& c) {
        return part->openLanes(c.a & (base::kTracks - 1), -1);
    });
    r.addCommand("motion.lanes.toggle", [part](const gui::UiCommand& c) {
        return part->toggleLane(c.a & (base::kTracks - 1), c.b);
    });
    r.addCommand("motion.lanes.clear", [part](const gui::UiCommand& c) {
        return part->clearLanes(c.a & (base::kTracks - 1), c.b);
    });
    r.addCommand("motion.open", [part](const gui::UiCommand& c) {
        const int t = c.a & (base::kTracks - 1);
        return c.c != 0 ? part->clearLanes(t, c.b) : part->openLanes(t, c.b);
    });
    r.addCommand("motion.clearStep", [part](const gui::UiCommand& c) {
        return domain::clearLocks(part->sh.bus(), part->at(c.a), c.b, c.c) > 0;
    });
    r.addCommand("motion.clear", [part](const gui::UiCommand& c) {
        if (noteData(c.b))
            return false;
        part->clearParameter(c.a, c.b, c.c);
        return true;
    });
    r.addCommand("motion.addLane", [part](const gui::UiCommand& c) {
        if (c.b < 0 || c.b >= model::kLockSlotCount || noteData(c.b))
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
        const auto target = part->at(track);
        const auto& lanes = part->lanesOf(track);
        const auto takes = std::count_if(lanes.begin(), lanes.end(), [&](const auto& lane) {
            return lane.pattern == target.pattern && ! noteData(lockSlotOfParam(lane.param)); // those are kept
        });
        if (takes > 0) // they are not among the parameters counted above
        {
            std::snprintf(line, sizeof line, "This also clears %d recorded take%s.", static_cast<int>(takes),
                          takes == 1 ? "" : "s");
            m.lines.emplace_back(line);
        }
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0;
        const auto generation = part->sh.bus().generation();
        m.onResult = [part, generation, target](int button) {
            if (button != 1)
                return;
            if (part->sh.bus().generation() == generation && part->sh.scene() == target.scene &&
                part->sh.pattern() == target.pattern)
                part->clearAll(target.track);
            else if (part->sh.ctx.host != nullptr) // the song went on behind the dialog
                part->sh.ctx.host->showToast("Another pattern is on now. Nothing was cleared");
        };
        part->sh.ctx.host->showMessage(std::move(m));
        return true;
    });
}
} // namespace app::track
