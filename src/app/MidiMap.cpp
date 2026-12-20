#include "app/MidiMap.h"

#include "app/ControllerHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "dsp/SampleBuffer.h"
#include "app/UiRouter.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/PluginParam.h"
#include "base/FxSlot.h"
#include "domain/FxEdits.h"
#include "domain/MidiFxEdits.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "gui/core/UiState.h"
#include "gui/screens/midifx/MidiFxKnobs.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/screens/plugin/PluginView.h"
#include "params/MidiFxTarget.h"
#include "params/Params.h"
#include "plugin/clap/RemoteControls.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <span>

namespace app
{
namespace
{
using Link = model::MidiLearn;
using Mark = gui::MidiMap::Mark;
using IdText = gui::FixedText<sizeof("4294967295")>; // decimal uint32_t and terminator
namespace mfx = params::midifx;
constexpr int kSustain = 64;
constexpr int kChannelMode = static_cast<int>(midi::CcRoute{}.channels.size());

bool learnable(int cc)
{
    // A pedal lifted during mapping must still release notes held before it.
    return cc >= 0 && cc < kChannelMode && cc != kSustain;
}

bool validSource(const Link& l)
{
    return learnable(l.controller) && l.channel >= 1 && l.channel <= base::kMidiChannels && l.mode >= 0 && l.mode <= 2;
}

bool sameSource(const Link& l, const std::string& port, int channel, int cc)
{
    return l.channel == channel && l.controller == cc && (l.port.empty() || l.port == port);
}

// Borrow the visible key and plug-in metadata during drawing. Only an actual tap needs an owned link.
struct Target
{
    int track = -1;
    std::string_view param, pluginId, pluginParam;
    mfx::Target midiFx;
};

bool sameTarget(const Link& l, const Target& target)
{
    if (l.track != target.track || l.pluginId != target.pluginId || l.pluginParam != target.pluginParam)
        return false;
    return target.midiFx ? mfx::target(l.param) == target.midiFx : l.param == target.param;
}

// A legacy selected-track link only controls the currently selected strip. Prefer an
// explicit track binding when both are present, and unlink just the one shown.
auto visibleTarget(const std::vector<Link>& links, const Target& target, int selected)
{
    auto dynamic = target;
    dynamic.track = -1;
    auto fallback = links.end();
    for (auto it = links.begin(); it != links.end(); ++it)
    {
        if (! validSource(*it))
            continue;
        if (sameTarget(*it, target))
            return it;
        if (target.track == selected && fallback == links.end() && sameTarget(*it, dynamic))
            fallback = it;
    }
    return fallback;
}

bool musical(const params::ParamSpec& p)
{
    // Keep track type, routing and system settings out of the performance controls.
    const auto k = p.key;
    if (! p.bind.bound())
        return false;
    return p.has(params::kLockable) || p.has(params::kStripTarget) || k.starts_with("env.") ||
           k.starts_with("lfo.") || k.starts_with("seq.") || k.starts_with("playback.grain") ||
           k.starts_with("playback.wave") || k.starts_with("midi.mix.") || k == "track.solo" ||
           k == "plugin.bypass" || k == "project.masterVolume" || k == "project.sendVolume" ||
           k == "project.headphoneVolume" || k == "project.monitorVolume" || k == "project.swing" ||
           k == "project.tempo" || k == "scene.bpm" || k == "midi.strum" ||
           ((k.starts_with("midi.cc3.p") || k.starts_with("midi.cc4.p")) && k.size() == 11);
}

int fxSlot(std::string_view key)
{
    const auto dot = key.find('.');
    if (dot == std::string_view::npos)
        return -1;
    for (int i = 0; i < base::kFxSlotCount; ++i)
        if (base::effectSlotPrefix(static_cast<base::FxSlot>(i)) == key.substr(0, dot))
            return i;
    return -1;
}

bool effectKey(std::string_view key)
{
    return fxSlot(key) >= 0 && key.find('.', key.find('.') + 1) != std::string_view::npos &&
           key.find(".plugin.c") == std::string_view::npos;
}

// Unrecognised rows stay in the project for round-tripping but must not consume normal MIDI.
bool knownTarget(AppContext& ctx, const Link& l)
{
    if (! l.pluginId.empty() || ! l.pluginParam.empty())
    {
        const auto dot = l.param.find('.');
        return ! l.pluginId.empty() && ! l.pluginParam.empty() &&
               (l.param == "plugin" || (fxSlot(l.param) >= 0 && std::string_view(l.param).substr(dot) == ".plugin"));
    }
    if (const auto* p = params::find(l.param))
        return musical(*p);
    return mfx::target(l.param) || (effectKey(l.param) && ctx.host->values().spec(l.param));
}

plugin::clap::Instance* instance(AppContext& ctx, int scene, int t, int slot)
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

// Resolve a displayed encoder once. A different plug-in page must never redirect a saved mapping.
Target targetOf(AppContext& ctx, std::string_view key, std::uint16_t scope, IdText& idText)
{
    if (key.empty())
        return {};
    const int scene = (scope >> 4) & (base::kScenes - 1), t = scope & (base::kTracks - 1);
    Target link;
    link.track = t;
    int slot = -1, knob = -1;
    if (const auto* p = params::find(key))
    {
        if (! musical(*p))
            return {};
        if (p->scope != params::ParamScope::Track)
            link.track = -1;
        link.param = key;
    }
    else if (gui::screens::MidiFxKnobs::parseKey(key, slot, knob))
    {
        const auto& tr = ctx.bus->project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
        const auto type = static_cast<mfx::Type>(tr.midiFx[static_cast<std::size_t>(slot)].type);
        if (! mfx::assignable(type, knob))
            return {};
        link.param = key;
        link.midiFx = {slot, type, knob};
        slot = -1; // the MIDI FX slot is part of the target key
    }
    else if (gui::screens::PluginKnobs::isKey(key) || track::PluginFx::parse(key, slot, knob))
    {
        auto* inst = instance(ctx, scene, t, slot);
        if (! inst)
            return {};
        std::uint32_t id = CLAP_INVALID_ID;
        if (slot < 0)
        {
            const auto* page = ctx.host->viewAs<gui::screens::PluginPageView>("plugin.page");
            if (! page)
                return {};
            const int index = gui::screens::pluginSlot(*page, key.back() - '1', ctx.state()->shift);
            id = page->slots[static_cast<std::size_t>(index)].id;
            link.param = "plugin";
        }
        else
        {
            auto* controls = ctx.plugins->fx().controls(scene, domain::fxEngineSlot(slot, t));
            const auto* parameter = controls ? controls->paramFor(knob % base::kKnobs, knob >= base::kKnobs) : nullptr;
            if (! parameter)
                return {};
            id = parameter->id;
            link.param = key.substr(0, key.rfind('.'));
        }
        if (! track::assignable(inst->param(id)))
            return {};
        link.pluginId = inst->info().id;
        if (const auto* desc = inst->lv2Description())
            link.pluginParam = track::portSymbol(*desc, id);
        else
        {
            idText.format("%u", static_cast<unsigned>(id));
            link.pluginParam = idText.view();
        }
        if (link.pluginParam.empty())
            return {};
    }
    else if (effectKey(key) && ctx.host->values().spec(key))
    {
        slot = fxSlot(key);
        link.param = key;
    }
    else
        return {};
    if (slot >= 0 && base::insertFxUnit(static_cast<base::FxSlot>(slot)) < 0)
        link.track = -1;
    return link;
}

int delta(int mode, int value)
{
    if (mode == 2)
        return value - 64;
    return value < 64 ? value : value - 128;
}

// The last absolute value wins. Relative messages must encounter the stops in order:
// a clockwise tick at maximum followed by a counterclockwise tick moves down one.
struct Step
{
    int amount;
    int next = -1;
};

struct Motion
{
    int value, first;
    std::span<const Step> steps;

    double scaled(double current, double lo, double hi, bool integral, bool bipolar) const;
};

double Motion::scaled(double current, double lo, double hi, bool integral, bool bipolar) const
{
    double v;
    if (first >= 0)
    {
        const double step = integral ? std::max(1.0, std::round((hi - lo) / 127)) : (hi - lo) / 127;
        v = std::clamp(current, lo, hi);
        for (int i = first; i >= 0;)
        {
            const auto& turn = steps[static_cast<std::size_t>(i)];
            v = std::clamp(v + turn.amount * step, lo, hi);
            i = turn.next;
        }
    }
    else if (bipolar)
    {
        const double centre = lo < 0 && hi > 0 ? 0 : (lo + hi) / 2;
        v = value < 64 ? std::lerp(lo, centre, value / 64.0) : std::lerp(centre, hi, (value - 64) / 63.0);
    }
    else
        v = std::lerp(lo, hi, value / 127.0);
    return std::clamp(integral ? std::round(v) : v, lo, hi);
}

void setPlugin(AppContext& ctx, const Link& l, int scene, int t, Motion motion)
{
    const int slot = fxSlot(l.param);
    if (l.param != "plugin" && (slot < 0 || ! l.param.ends_with(".plugin")))
        return;
    auto* inst = instance(ctx, scene, t, slot);
    if (! inst || inst->info().id != l.pluginId || l.pluginParam.empty())
        return;
    std::uint32_t id = CLAP_INVALID_ID;
    if (const auto* desc = inst->lv2Description())
        id = track::portId(*desc, l.pluginParam);
    else
    {
        const auto* end = l.pluginParam.data() + l.pluginParam.size();
        const auto r = std::from_chars(l.pluginParam.data(), end, id);
        if (r.ec != std::errc{} || r.ptr != end)
            return;
    }
    const auto* p = inst->param(id);
    if (track::assignable(p))
        inst->setValue(id, motion.scaled(inst->value(id), p->minValue, p->maxValue,
                                  p->stepped(), p->minValue < 0 && p->maxValue > 0));
}
} // namespace

// Build the CC/channel index only on a map change. A bucket normally contains one link,
// or one per device using that CC. All scratch capacity is reserved outside the drain loop.
struct MidiMap::Dispatch
{
    static constexpr auto none = std::string_view::npos;
    struct Entry
    {
        std::size_t next = none;
        int value = -1, first = -1, last = -1;
        int order = 0;
    };
    std::vector<std::size_t> heads, changed;
    std::vector<Entry> entries;
    std::vector<Step> steps;

    static std::size_t bucket(int channel, int cc)
    {
        return static_cast<std::size_t>(cc * base::kMidiChannels + channel - 1);
    }

    void reset(std::size_t count)
    {
        heads.assign(count ? kChannelMode * base::kMidiChannels : 0, none);
        entries.assign(count, {});
        changed.clear();
        changed.reserve(count);
        steps.clear();
    }

    void add(std::size_t index, const Link& l)
    {
        auto& head = heads[bucket(l.channel, l.controller)];
        auto& e = entries[index];
        e.next = head;
        head = index;
        // LENGTH depends on START, then LOOP START depends on both.
        if (l.param == "playback.length")
            e.order = 1;
        else if (l.param == "playback.loopStart")
            e.order = 2;
        if (l.mode != 0 && steps.capacity() == 0)
            steps.reserve(MidiHost::kSlots * midi::PortManager::kTapQueue);
    }

    void receive(const Links& links, const std::string& port, const midi::MappedCc& m)
    {
        auto index = none;
        for (auto i = heads[bucket(m.channel, m.number)]; i != none; i = entries[i].next)
        {
            if (links[i].port == port)
            {
                index = i;
                break;
            }
            if (links[i].port.empty() && index == none)
                index = i;
        }
        if (index == none)
            return;
        auto& e = entries[index];
        const int mode = links[index].mode;
        if (! mode)
        {
            if (e.value < 0)
                changed.push_back(index);
            e.value = m.value;
            return;
        }
        const int amount = delta(mode, m.value);
        if (! amount)
            return;
        const auto next = static_cast<int>(steps.size());
        if (e.last < 0)
        {
            changed.push_back(index);
            e.first = next;
        }
        else
        {
            auto& prev = steps[static_cast<std::size_t>(e.last)];
            if ((prev.amount > 0) == (amount > 0))
            {
                prev.amount += amount;
                return;
            }
            prev.next = next;
        }
        steps.push_back({amount});
        e.last = next;
    }

    void flush(MidiMap& map)
    {
        if (changed.empty())
            return;
        std::sort(changed.begin(), changed.end(), [&](auto a, auto b) {
            return entries[a].order == entries[b].order ? a < b : entries[a].order < entries[b].order;
        });
        for (const auto index : changed)
        {
            map.apply(index);
            auto& e = entries[index];
            e.value = e.first = e.last = -1;
        }
        changed.clear();
        steps.clear();
    }
};

MidiMap::MidiMap(AppContext& context) : ctx_(context), dispatch_(std::make_unique<Dispatch>())
{
    refresh();
}

MidiMap::~MidiMap()
{
    if (ctx_.midi)
        ctx_.midi->setCcRoutes({});
}

void MidiMap::control(const hal::ControlEvent& e, double nowMs)
{
    using Kind = hal::ControlEvent::Kind;
    if (e.source >= hal::kSourceMidi)
        return;
    if (e.control != hal::Control::Shift)
    {
        if (e.kind == Kind::Press || e.kind == Kind::Turn || e.kind == Kind::Touch || e.source == hal::kSourceStrip)
        {
            taps_ = 0;
            downMs_ = -1;
        }
        return;
    }
    const double ms = e.timeNs > 0 ? static_cast<double>(e.timeNs) / 1e6 : nowMs;
    if (e.kind == Kind::Press)
    {
        if (downMs_ >= 0)
            return;
        if (ms < lastUpMs_ || ms - lastUpMs_ > 350 || source_ != e.source)
            taps_ = 0;
        source_ = e.source;
        downMs_ = ms;
    }
    else if (e.kind == Kind::Release && source_ == e.source && downMs_ >= 0)
    {
        if (ms < downMs_ || ms - downMs_ > 300 || ctx_.host->popupOpen())
            taps_ = 0;
        else if (++taps_ == 3)
        {
            taps_ = 0;
            toggle();
        }
        lastUpMs_ = ms;
        downMs_ = -1;
    }
}

void MidiMap::toggle()
{
    const bool wasActive = active_;
    refresh();
    if (wasActive && ! active_)
        return;
    if (! active_)
    {
        if (ctx_.controllers && ctx_.controllers->learnState() != ControllerHost::Learn::Idle)
        {
            ctx_.host->showToast("Finish controller learn first");
            return;
        }
        draft_ = saved_;
        active_ = true;
        message_ = "Tap a parameter, then move a MIDI control";
        route();
        ctx_.host->requestRedraw();
        return;
    }
    frame(); // include the final turn, even if the key releases were drained in the same UI tick
    if (! active_)
        return;
    const edit::ExchangeSlot<Links> slot{
        [](model::Project& p, const edit::StructuralChange&) noexcept -> Links& { return p.midiLearn; },
        {edit::Structure::MidiLearn, base::Scope::project()}};
    if (draft_ != saved_ &&
        ! ctx_.bus->execute(edit::makeSetValue("MIDI MAP", slot, draft_, edit::Coalesce::No)))
    {
        message_ = "Could not apply links. Try again or cancel";
        return;
    }
    saved_ = std::move(draft_);
    historyState_ = ctx_.bus->history().state();
    active_ = false;
    waiting_ = {};
    draft_.clear();
    route();
    ctx_.host->showToast("MIDI MAP  /  " + std::to_string(saved_.size()) + " linked in project");
}

void MidiMap::cancel()
{
    active_ = false;
    draft_.clear();
    waiting_ = {};
    route();
    ctx_.host->showToast("MIDI MAP cancelled");
}

std::string_view MidiMap::status() const
{
    return hasInput_ ? std::string_view(message_) : "No MIDI input. Connect or enable MIDI IN";
}

void MidiMap::cycleMode()
{
    if (! waiting_.param.empty())
        frame(); // a turn already received belongs to the old mode
    if (! active_)
        return;
    mode_ = (mode_ + 1) % 3;
    ctx_.host->requestRedraw();
}

void MidiMap::refresh()
{
    const auto generation = ctx_.bus->generation();
    const auto state = ctx_.bus->history().state();
    if (generation_ == generation && historyState_ == state)
        return;
    historyState_ = state;
    const auto& links = ctx_.bus->project().midiLearn;
    if (generation_ == generation && saved_ == links)
        return;
    generation_ = generation;
    saved_ = links;
    if (active_)
        cancel(); // another project, or undo/redo changed the map itself
    else
        route();
}

void MidiMap::route()
{
    if (! ctx_.midi)
        return;
    ++revision_;
    lastSlot_ = -1;
    MidiHost::CcRoutes routes;
    if (active_)
    {
        auto& r = routes[""];
        r.revision = revision_;
        r.channels.fill(UINT16_MAX);
        r.channels[kSustain] = 0;
    }
    else
    {
        dispatch_->reset(saved_.size());
        // Insert backwards so the first valid row wins if an imported file has duplicate inputs.
        for (std::size_t i = saved_.size(); i-- > 0;)
        {
            const auto& l = saved_[i];
            if (! validSource(l) || l.track < -1 || l.track >= base::kTracks || ! knownTarget(ctx_, l))
                continue;
            dispatch_->add(i, l);
            auto& r = routes[l.port];
            r.revision = revision_;
            r.channels[static_cast<std::size_t>(l.controller)] |= static_cast<std::uint16_t>(1u << (l.channel - 1));
        }
    }
    ctx_.midi->setCcRoutes(std::move(routes));
}

Mark MidiMap::mark(std::string_view key, std::uint16_t scope) const
{
    IdText idText;
    const auto target = targetOf(ctx_, key, scope, idText);
    if (target.param.empty())
        return {};
    if (sameTarget(waiting_, target))
        return {Mark::Waiting};
    const auto it = visibleTarget(draft_, target, ctx_.state()->selectedTrack - 1);
    if (it == draft_.end())
        return {Mark::Free};
    std::string_view input = it->port.empty() ? "ANY" : std::string_view(it->port);
    if (ctx_.midi)
        for (const auto& slot : ctx_.midi->slots())
            if (slot && slot->id == it->port)
                input = slot->name;
    return {Mark::Linked, it->channel, it->controller, it->mode, input};
}

void MidiMap::tap(std::string_view key, std::uint16_t scope, std::string_view label)
{
    // Input and MIDI are drained separately. Complete any preceding gesture before rearming.
    if (! waiting_.param.empty())
        frame();
    else
        refresh();
    if (! active_ || ctx_.host->popupOpen())
        return;
    IdText idText;
    const auto target = targetOf(ctx_, key, scope, idText);
    const bool disarm = sameTarget(waiting_, target);
    waiting_ = {};
    if (target.param.empty())
        message_ = "Unavailable. Tap a highlighted parameter";
    else if (disarm)
        message_ = "Tap another parameter to map";
    else
    {
        const auto* spec = label.empty() ? ctx_.host->values().spec(key) : nullptr;
        if (spec)
            label = spec->label;
        label_ = target.track < 0 ? "" : "T" + std::to_string(target.track + 1) + " ";
        label_ += label.empty() ? key : label;
        const auto it = visibleTarget(draft_, target, ctx_.state()->selectedTrack - 1);
        if (it != draft_.end())
        {
            draft_.erase(it);
            message_ = label_ + " unlinked. Tap again to map";
        }
        else
        {
            waiting_.track = target.track;
            if (target.midiFx)
                waiting_.param = mfx::keyOf(target.midiFx);
            else
                waiting_.param = target.param;
            waiting_.pluginId = target.pluginId;
            waiting_.pluginParam = target.pluginParam;
            message_ = label_ + "  /  Move a MIDI control";
        }
    }
    route(); // invalidate any messages already in the readers' queues
    ctx_.host->requestRedraw();
}

void MidiMap::learn(int slot, int channel, int cc)
{
    const auto& port = *ctx_.midi->slots()[static_cast<std::size_t>(slot)];
    const bool moved = std::erase_if(draft_, [&](const Link& l) { return sameSource(l, port.id, channel, cc); }) != 0;
    waiting_.channel = channel;
    waiting_.controller = cc;
    waiting_.port = port.id;
    waiting_.mode = mode_;
    draft_.push_back(std::move(waiting_));
    waiting_ = {};
    message_ = (moved ? "Moved  " : "Linked  ") + label_ + "  /  CH " + std::to_string(channel) +
               "  CC " + std::to_string(cc) + "  /  " + port.name;
    ctx_.host->requestRedraw();
}

void MidiMap::frame()
{
    refresh();
    if (active_ && ! waiting_.param.empty() && ctx_.host->popupOpen())
    {
        waiting_ = {};
        message_ = "Tap a parameter to resume mapping";
        route(); // a hidden target must not silently learn a stray CC
    }
    if (! ctx_.midi || (! active_ && saved_.empty()))
        return;
    auto& ports = ctx_.midi->ports();
    bool any = false;
    midi::MappedCc first;
    int source = -1;
    for (int slot = 0; slot < MidiHost::kSlots; ++slot)
    {
        if (! ports.hasInput(slot) || ! ctx_.midi->slots()[static_cast<std::size_t>(slot)])
            continue;
        any = true;
        const auto& port = *ctx_.midi->slots()[static_cast<std::size_t>(slot)];
        midi::MappedCc m;
        for (std::size_t i = 0; i < midi::PortManager::kTapQueue && ports.takeCc(slot, m); ++i)
        {
            if (m.revision != revision_)
                continue;
            if (active_)
            {
                if (source < 0 || m.timeNs < first.timeNs)
                {
                    first = m;
                    source = slot;
                }
                continue;
            }
            dispatch_->receive(saved_, port.id, m);
        }
    }
    if (source >= 0)
    {
        const auto& port = *ctx_.midi->slots()[static_cast<std::size_t>(source)];
        if (! waiting_.param.empty())
            learn(source, first.channel, first.number);
        else if (source != lastSlot_ || first.channel != lastChannel_ || first.number != lastCc_ ||
                 port.name != lastPortName_)
        {
            message_ = "CH " + std::to_string(first.channel) + "  CC " + std::to_string(first.number) +
                       "  /  Tap a parameter  /  " + port.name;
            ctx_.host->requestRedraw();
        }
        if (port.name != lastPortName_)
            lastPortName_ = port.name;
        lastSlot_ = source;
        lastChannel_ = first.channel;
        lastCc_ = first.number;
    }
    if (! active_ && ! dispatch_->changed.empty())
    {
        dispatch_->flush(*this);
        // These edits can change the value history, never the mapping itself.
        historyState_ = ctx_.bus->history().state();
    }
    if (hasInput_ != any && active_)
        ctx_.host->requestRedraw();
    hasInput_ = any;
}

void MidiMap::apply(std::size_t index)
{
    const auto& l = saved_[index];
    const auto& e = dispatch_->entries[index];
    const Motion motion{e.value, e.first, dispatch_->steps};
    const auto scope = ctx_.state()->trackScope(l.track + 1);
    const int scene = scope >> 4, t = scope & (base::kTracks - 1);
    auto& values = ctx_.host->values();
    if (! l.pluginId.empty())
        setPlugin(ctx_, l, scene, t, motion);
    else if (const auto x = mfx::target(l.param))
    {
        const auto& project = ctx_.bus->project();
        const auto& tr = project.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
        const auto& slot = tr.midiFx[static_cast<std::size_t>(x.slot)];
        if (slot.type != static_cast<int>(x.type) || ! domain::midifx::takesMidiFx(tr.type))
            return;
        const auto k = static_cast<std::size_t>(x.knob);
        const auto& d = mfx::def(x.type)->values[k];
        const auto v = motion.scaled(slot.values[k], d.lo, d.hi, true, d.lo < 0 && d.hi > 0);
        ctx_.bus->execute(domain::midifx::setValue(project, scene, t, x.slot, x.knob, static_cast<int>(v)));
    }
    else if (const auto* p = params::find(l.param))
    {
        double current = l.mode ? static_cast<double>(values.get(l.param, scope)) : 0;
        if (p->type == params::ParamType::Frames)
        {
            // Use the loaded region, never the project format's maximum number of frames.
            const auto* sample = ctx_.samples ? ctx_.samples->tracks().current(base::SceneIndex {scene},
                                                                               base::TrackIndex {t}) : nullptr;
            if (! sample || sample->frames <= 0)
                return;
            const double frames = static_cast<double>(sample->frames);
            const double start = std::clamp(static_cast<double>(values.get("playback.start", scope)), 0.0, frames - 1);
            const double len = static_cast<double>(values.get("playback.length", scope));
            const double end = len > 0 ? std::min(frames, start + len) : frames;
            const bool loop = p->id == params::ParamId::PlaybackLoopStart;
            const bool length = p->id == params::ParamId::PlaybackLength;
            const double lo = length ? 1 : loop ? start : 0;
            const double hi = length ? frames - start : loop ? end - 1 : frames - 1;
            const double v = length && current <= 0 ? hi : std::clamp(current, lo, hi);
            values.set(l.param, scope, static_cast<float>(motion.scaled(v, lo, hi, true, false)));
            ctx_.host->requestRedraw();
            return;
        }
        const bool mix = p->key.starts_with("midi.mix.");
        if (mix && current < 0)
            current = p->id == params::ParamId::MidiMixVolume ? 100 : p->id == params::ParamId::MidiMixPan ? 64 : 0;
        double hi = p->maxValue;
        if ((p->key.starts_with("midi.cc3.p") || p->key.starts_with("midi.cc4.p")) && p->key.size() == 11 &&
            values.get(l.param + ".mode", scope) == 0)
            hi = 127;
        const double v = l.mode == 0 && ! mix && hi == p->maxValue ? p->fromMidi(motion.value)
            : motion.scaled(current, mix ? 0 : p->minValue, hi, p->integral(), p->has(params::kBipolar));
        values.set(l.param, scope, static_cast<float>(v));
    }
    else if (effectKey(l.param))
    {
        const auto* s = values.spec(l.param);
        if (! s)
            return;
        const double current = l.mode ? static_cast<double>(values.get(l.param, scope)) : 0;
        const double v = motion.scaled(current, static_cast<double>(s->minValue), static_cast<double>(s->maxValue),
                                       s->kind != gui::ColumnSpec::Kind::Continuous, s->bipolar);
        values.set(l.param, scope, static_cast<float>(v));
    }
    ctx_.host->requestRedraw();
}
} // namespace app
