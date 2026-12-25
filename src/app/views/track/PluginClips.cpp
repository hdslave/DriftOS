// Hold a step and turn a displayed instrument or insert parameter. No change to the trigger or preset.
#include "app/PluginHost.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/PluginParam.h"
#include "app/views/track/TrackShared.h"
#include "base/FxSlot.h"
#include "base/PluginClips.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/screens/plugin/PluginView.h"
#include "plugin/clap/RemoteControls.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace app::track
{
plugin::clap::Instance* livePlugin(AppContext& ctx, int scene, int t, int slot)
{
    auto* host = ctx.plugins;
    if (! host)
        return nullptr;
    if (slot >= 0)
    {
        if (! host->currentFx(scene, slot, t))
            return nullptr;
        return &host->fx().node(scene, domain::fxEngineSlot(slot, t))->instance();
    }
    const auto& tr = ctx.bus->project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
    if (tr.type != model::TrackType::Plugin || ! host->tracks().live(scene, t))
        return nullptr;
    auto& inst = host->tracks().node(scene, t)->instance();
    return inst.info().id == tr.plugin.id ? &inst : nullptr;
}

const plugin::clap::ParamInfo* visibleControl(Shared& sh, plugin::clap::Instance& inst, int slot, int control,
                                            std::string_view& group, bool& fine)
{
    using namespace gui::screens;
    if (slot < 0)
    {
        const auto* page = sh.ctx.host->viewAs<PluginPageView>("plugin.page");
        if (! page || page->status != PluginPageView::Status::Live || control < 0 || control >= base::kKnobs)
            return nullptr;
        const bool shift = sh.ctx.state()->shift;
        const int n = pluginSlot(*page, control, shift);
        fine = shift && n == control;
        group = page->pageName;
        return inst.param(page->slots[static_cast<unsigned>(n)].id);
    }
    auto* bank = sh.ctx.plugins->fx().controls(sh.scene(), domain::fxEngineSlot(slot, sh.track()));
    return bank ? bank->paramFor(control % base::kKnobs, control >= base::kKnobs) : nullptr;
}

namespace
{
using Clip = model::PluginClip;
using Instance = plugin::clap::Instance;
using Controls = plugin::clap::RemoteControls;

double turn(const Clip& lane, double from, int delta, bool fine)
{
    double amount = lane.stepped ? 1 : (lane.high - lane.low) / Controls::kDetentsPerRange;
    if (fine && ! lane.stepped)
        amount /= Controls::kFineFactor;
    return std::clamp(from + delta * amount, lane.low, lane.high);
}

float norm(const Clip& lane, double value)
{
    return lane.low < lane.high ? static_cast<float>(std::clamp((value - lane.low) / (lane.high - lane.low), 0., 1.)) : 0;
}

struct Clips final : gui::screens::ClipEditor
{
    explicit Clips(Shared& shared) : sh(shared) {}
    Shared& sh;
    mutable std::array<std::string, base::kKnobs> text;
    mutable Clip last;
    mutable int lastScene = -1, lastPattern = -1, lastStep = 0;
    mutable std::uint64_t lastProject = 0, lastHold = 0;
    mutable const Instance* lastInstance = nullptr;

    const auto& lanes() const
    {
        return sh.project().scenes[static_cast<unsigned>(sh.scene())].patterns[static_cast<unsigned>(sh.pattern())].pluginClips;
    }
    const Clip* get(int index) const
    {
        for (const auto& c : lanes())
            if (c.track == sh.track() && index-- == 0)
                return &c;
        return nullptr;
    }
    int count() const override
    {
        return static_cast<int>(std::ranges::count(lanes(), sh.track(), &Clip::track));
    }
    int focus(int& step) const override
    {
        if (lastProject == sh.bus().generation() && sh.scene() == lastScene && sh.pattern() == lastPattern)
        {
            int i = 0;
            for (const auto& c : lanes())
                if (c.track == sh.track())
                {
                    if (c.matches(last))
                    {
                        step = lastStep;
                        return i;
                    }
                    ++i;
                }
        }
        return 0;
    }
    bool save(Clip c, std::uint64_t gesture = 0) const
    {
        const edit::StepAt at {base::SceneIndex{sh.scene()}, base::PatternIndex{sh.pattern()},
                               base::TrackIndex{sh.track()}, 0};
        return sh.bus().execute(std::make_unique<edit::SetPluginClip>(at, std::move(c), gesture));
    }
    gui::screens::ClipRow row(int index) const override
    {
        gui::screens::ClipRow r;
        const auto* c = get(index);
        if (! c)
            return r;
        r.name = c->name;
        r.device = c->device;
        r.group = c->group;
        r.insert = c->insert;
        r.enabled = c->enabled;
        r.base = norm(*c, c->baseValue);
        const int len = sh.playedSteps(sh.project().scenes[static_cast<unsigned>(sh.scene())]
                                          .patterns[static_cast<unsigned>(sh.pattern())].length);
        for (const auto& p : c->points)
            if (p.step >= 0 && p.step < base::kStepsPerPattern)
            {
                r.points[static_cast<unsigned>(p.step)] = {norm(*c, p.value), p.latch};
                ++r.count;
                if (p.step >= len)
                    ++r.outside;
            }
        if (c->insert < -1 || c->insert >= base::kInsertsPerTrack)
            return r;
        const int slot = c->insert < 0 ? -1 : static_cast<int>(base::insertFxSlot(c->insert));
        auto* inst = livePlugin(sh.ctx, sh.scene(), sh.track(), slot);
        if (inst && inst->info().id == c->pluginId)
        {
            const auto id = inst->lv2Description() ? portId(*inst->lv2Description(), c->symbol) : c->paramId;
            const auto* p = inst->param(id);
            r.available = assignable(p) && p->minValue == c->low && p->maxValue == c->high && p->stepped() == c->stepped;
            if (r.available)
                r.base = norm(*c, inst->value(id));
        }
        return r;
    }
    void edit(int index, int step, Action action, int amount, unsigned stroke) const override;
    bool accepts(std::string_view key) const override
    {
        int slot = -1, control = -1;
        return gui::screens::PluginKnobs::isKey(key) ||
               (PluginFx::parse(key, slot, control) && base::insertFxUnit(static_cast<base::FxSlot>(slot)) >= 0);
    }
    bool held(std::string_view key, int knob, gui::ParamColumnModel* column, int delta, bool fine) const override;
    int heldLocks(std::string_view key, int knob, bool clear) const override;

private:
    // The plug-in parameter a knob shows (`param` null: none that can be locked) and its lane in the pattern, if any.
    struct Target
    {
        bool plugin = false, instrument = false;
        Instance* inst = nullptr;
        const plugin::clap::ParamInfo* param = nullptr;
        std::string_view group;
        Clip clip;
        const Clip* lane = nullptr;
    };
    Target target(std::string_view key, int knob, bool& fine) const;
};

Clips::Target Clips::target(std::string_view key, int knob, bool& fine) const
{
    using namespace gui::screens;
    Target t;
    int slot = -1, control = -1;
    t.instrument = PluginKnobs::isKey(key);
    t.plugin = t.instrument || PluginFx::parse(key, slot, control);
    if (! t.plugin)
        return t;
    const int insert = t.instrument ? -1 : base::insertFxUnit(static_cast<base::FxSlot>(slot));
    if (! t.instrument && insert < 0)
        return t; // bus effects have no track-local step grid
    t.inst = livePlugin(sh.ctx, sh.scene(), sh.track(), slot);
    if (! t.inst || ! sh.ctx.host)
        return t;
    const auto* p = visibleControl(sh, *t.inst, slot, t.instrument ? knob : control, t.group, fine);
    if (! assignable(p))
        return t;
    t.clip.track = sh.track();
    t.clip.insert = insert;
    t.clip.pluginId = t.inst->info().id;
    if (const auto* desc = t.inst->lv2Description())
    {
        t.clip.symbol = portSymbol(*desc, p->id);
        if (t.clip.symbol.empty())
            return t;
    }
    else
        t.clip.paramId = p->id;
    const auto it = std::ranges::find_if(lanes(), [&](const auto& l) { return t.clip.matches(l); });
    if (it != lanes().end())
    {
        if (it->low != p->minValue || it->high != p->maxValue || it->stepped != p->stepped())
            return t;
        t.lane = &*it;
    }
    t.param = p;
    return t;
}

int Clips::heldLocks(std::string_view key, int knob, bool clear) const
{
    bool fine = true;
    const auto t = target(key, knob, fine);
    if (! t.plugin)
        return -1;
    if (t.param == nullptr || t.lane == nullptr || ! fine) // not fine: a control of the upper bank
        return 0;
    const auto steps = sh.ctx.state()->heldPatternSteps();
    Clip c = *t.lane;
    const auto n = std::erase_if(c.points, [&](const auto& point) {
        return point.step >= 0 && point.step < base::kStepsPerPattern && steps[static_cast<std::size_t>(point.step)];
    });
    if (clear && n > 0 && save(std::move(c)))
        lastHold = 0; // the same hold may lock it again: a new undo step
    return static_cast<int>(n);
}

bool Clips::held(std::string_view key, int knob, gui::ParamColumnModel* column, int delta, bool fine) const
{
    const auto t = target(key, knob, fine);
    if (! t.plugin)
        return false;
    if (column)
        column->disabled = true;
    const auto& state = *sh.ctx.state();
    const int step = state.heldPatternStep() - 1;
    if (t.param == nullptr || step < 0 || step >= base::kStepsPerPattern)
        return true;
    auto* inst = t.inst;
    const auto* p = t.param;
    const auto id = p->id;
    const int insert = t.clip.insert;
    if (column)
    {
        column->disabled = false;
        if (t.lane != nullptr)
            if (const auto* point = t.lane->point(step))
            {
                column->value = t.instrument ? norm(*t.lane, point->value) : static_cast<float>(point->value);
                column->locked = true;
                auto& label = text[static_cast<unsigned>(knob)];
                label = inst->valueText(id, point->value);
                column->valueText = label;
                column->subReadout = point->latch ? "LATCH" : "";
            }
        return true;
    }
    Clip c = t.lane != nullptr ? *t.lane : t.clip;
    if (t.lane == nullptr && ! delta)
        return true;
    if (t.lane == nullptr && count() >= base::kPluginLanes)
    {
        sh.toast("PLUGIN CLIPS FULL");
        return true;
    }
    if (lastHold && lastHold == state.stepGesture &&
        (lastProject != sh.bus().generation() || lastScene != sh.scene() || lastPattern != sh.pattern() ||
         last.track != sh.track() || (last.insert == insert && lastInstance != inst)))
    {
        sh.toast("Release step to change target");
        return true;
    }
    c.device = inst->info().name;
    c.name = p->name;
    c.group = t.group.empty() ? std::string_view(p->module) : t.group;
    c.low = p->minValue;
    c.high = p->maxValue;
    c.stepped = p->stepped();
    c.baseValue = inst->value(id);
    const auto steps = state.heldPatternSteps();
    for (int s = 0; s < base::kStepsPerPattern; ++s)
        if (steps[s])
        {
            const auto* old = c.point(s);
            if (delta)
                c.put({s, turn(c, old ? old->value : c.baseValue, delta, fine), old && old->latch});
            else if (old)
                c.put({s, old->value, ! old->latch});
        }
    if (save(c, delta ? state.stepGesture : 0))
    {
        last = c;
        lastScene = sh.scene();
        lastPattern = sh.pattern();
        lastProject = sh.bus().generation();
        lastStep = step;
        lastHold = state.stepGesture;
        lastInstance = inst;
        if (const auto* point = c.point(step))
        {
            char msg[128];
            std::snprintf(msg, sizeof msg, "%s  /  STEP %02d  /  %s", c.name.c_str(), step + 1,
                          inst->valueText(id, point->value).c_str());
            sh.toast(msg);
        }
    }
    return true;
}

void Clips::edit(int index, int step, Action action, int amount, unsigned stroke) const
{
    if (action == Undo)
    {
        sh.bus().undo();
        return;
    }
    const auto* source = get(index);
    if (! source || step < 0 || step >= base::kStepsPerPattern)
        return;
    auto c = *source;
    const auto* p = c.point(step);
    const auto info = row(index);
    if (action == Delete || action == Details)
    {
        gui::MessageRequest m;
        const bool remove = action == Delete;
        m.title = remove ? "DELETE CLIP" : "CLIP DETAILS";
        m.lines.push_back(c.device + " / " + c.name);
        char buf[128];
        std::snprintf(buf, sizeof buf, "Track %02d   Pattern %02d   %d locks", sh.track() + 1, sh.pattern() + 1, info.count);
        m.lines.emplace_back(buf);
        if (remove)
        {
            m.defaultButton = 0;
            m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"DELETE", gui::ButtonStyle::Destructive}};
            const auto generation = sh.bus().generation();
            const int scene = sh.scene(), pattern = sh.pattern();
            m.onResult = [this, generation, scene, pattern, index, c](int button) mutable {
                if (button != 1 || generation != sh.bus().generation() || scene != sh.scene() ||
                    pattern != sh.pattern())
                    return;
                const auto* clip = get(index);
                if (clip == nullptr || *clip != c)
                    return;
                c.points.clear();
                save(c);
            };
        }
        else
        {
            std::snprintf(buf, sizeof buf, "%s base %.1f%%   /   %d beyond length",
                          info.available ? "Live" : "Unavailable, last", 100.0 * static_cast<double>(info.base), info.outside);
            m.lines.emplace_back(buf);
            std::string steps = "Steps";
            for (const auto& point : c.points)
            {
                if (steps.size() > 45)
                {
                    steps += " ...";
                    break;
                }
                steps += " " + std::to_string(point.step + 1);
                if (point.latch)
                    steps += "*";
            }
            m.lines.push_back(std::move(steps));
            m.lines.emplace_back("* Latch until the next lock");
            m.buttons = {{"CLOSE", gui::ButtonStyle::Plain}};
        }
        sh.ctx.host->showMessage(std::move(m));
        return;
    }
    if (action == Toggle)
        c.enabled = ! c.enabled;
    else if (action == Clear)
        std::erase_if(c.points, [step](const auto& point) { return point.step == step; });
    else if (action == End && p)
        c.put({step, p->value, amount == 0 ? ! p->latch : amount > 0});
    else if ((action == Turn || action == Draw) && c.low < c.high)
    {
        const double range = c.high - c.low;
        double v = action == Draw ? c.low + std::clamp(amount, 0, 1000) * range / 1000.0
                                  : turn(c, p ? p->value : c.low + static_cast<double>(info.base) * range, amount, sh.ctx.state()->shift);
        if (c.stepped)
            v = std::clamp(std::round(v), c.low, c.high);
        c.put({step, v, p && p->latch});
    }
    else
        return;
    const auto gesture = stroke ? (std::uint64_t{1} << 63) | stroke :
                         action == Turn ? (std::uint64_t{1} << 62) | static_cast<unsigned>(step) : 0;
    save(std::move(c), gesture);
}
} // namespace

void registerPluginClips(UiRouter& r, Shared& sh)
{
    auto clips = std::make_shared<Clips>(sh);
    r.addView("plugin.clips", [clips] { return static_cast<const gui::screens::ClipEditor*>(clips.get()); });
}
} // namespace app::track
