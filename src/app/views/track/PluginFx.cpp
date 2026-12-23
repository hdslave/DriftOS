#include "app/views/track/PluginFx.h"

#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/PluginParam.h"
#include "app/views/track/TrackShared.h"

#include "base/os/Time.h"
#include "domain/FxEdits.h"
#include "gui/core/PluginLabel.h"
#include "gui/screens/effects/ChainScreens.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/lv2/Metadata.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>

namespace app::track
{
namespace
{
constexpr int kControls = plugin::clap::RemoteControls::kSlots;

// Remote pages have eight slots. SHIFT on encoders 1 and 2 addresses slots 7 and 8.
int encoderFor(int control) noexcept { return control % base::kKnobs; }
constexpr int kFineDetents = plugin::clap::RemoteControls::kDetentsPerRange * plugin::clap::RemoteControls::kFineFactor;

// The keys, built once ("fx1.plugin.c1" …): the views columns() hands out.
const std::array<std::array<std::string, kControls>, base::kFxSlotCount>& keyNames()
{
    static const auto names = []
    {
        std::array<std::array<std::string, kControls>, base::kFxSlotCount> n;
        for (std::size_t s = 0; s < base::kFxSlotCount; ++s)
            for (std::size_t c = 0; c < kControls; ++c)
                n[s][c] = std::string(base::effectSlotPrefix(static_cast<base::FxSlot>(s))) + ".plugin.c" + std::to_string(c + 1);
        return n;
    }(); // rt-ok: message-thread constant table, built at first use
    return names;
}

bool lessNoCase(const std::string& a, const std::string& b)
{
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y)
                                        { return std::tolower(x) < std::tolower(y); });
}

std::string_view pluginFormat(std::string_view id) noexcept
{
    return id.starts_with(plugin::lv2::kIdPrefix) ? "LV2" : "CLAP";
}

bool declaresEffect(const std::vector<std::string>& features)
{
    return std::find(features.begin(), features.end(), "audio-effect") != features.end(); // CLAP's feature name
}

std::uint32_t mix(std::uint32_t h, std::uint64_t v) noexcept
{
    return (h ^ static_cast<std::uint32_t>(v ^ (v >> 32))) * 16777619u;
}

std::uint32_t nowMs() noexcept
{
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(base::os::monotonicNs() / 1000000));
}

void sceneTrackOf(int scope, int& scene, int& track) noexcept
{
    scene = (scope >> 4) & (base::kScenes - 1);
    track = scope & (base::kTracks - 1);
}
} // namespace

PluginFx::PluginFx(Shared& shared) : sh_(shared) {}

PluginFx::XyTarget PluginFx::bind(int slot, int scope) const
{
    int scene = 0, track = 0;
    sceneTrackOf(scope, scene, track);
    if (! base::validFxSlot(slot))
        return {};
    return {slot, scene, track, live(slot, scene, track).generation};
}

bool PluginFx::parse(std::string_view key, int& slot, int& control) noexcept
{
    for (int s = 0; s < base::kFxSlotCount; ++s)
    {
        const auto p = base::effectSlotPrefix(static_cast<base::FxSlot>(s));
        constexpr std::string_view kMid = ".plugin.c";
        if (key.size() == p.size() + kMid.size() + 1 && key.substr(0, p.size()) == p &&
            key.substr(p.size(), kMid.size()) == kMid)
        {
            const char d = key.back();
            if (d < '1' || d > '0' + kControls)
                return false;
            slot = s;
            control = d - '1';
            return true;
        }
    }
    return false;
}

PluginFx::Live PluginFx::live(int slot, int scene, int track) const
{
    Live l;
    auto* host = sh_.ctx.plugins;
    if (! host || ! host->currentFx(scene, slot, track))
        return l;
    const int e = domain::fxEngineSlot(slot, track);
    auto& fx = host->fx();
    l.controls = fx.controls(scene, e);
    l.screen = fx.screen(scene, e);
    l.instance = &fx.node(scene, e)->instance();
    l.generation = fx.generation(scene, e);
    return l;
}

bool PluginFx::editorOf(int slot, int scene, int track) const
{
    // SEND and MASTER belong to no track: their EDITOR is the same whichever track is selected.
    return editor_.slot == slot && editor_.scene == scene &&
           (base::insertFxUnit(static_cast<base::FxSlot>(slot)) < 0 || editor_.track == track) && editorOpen();
}

std::uint8_t shiftFallback(const std::array<std::string_view, 6>& columns,
                           std::array<std::string_view, 6>& shifted) noexcept
{
    if (std::all_of(shifted.begin(), shifted.end(), [](auto key) { return key.empty(); }))
        return 0; // no SHIFT page: SHIFT already turns every knob finely
    std::uint8_t fine = 0;
    for (std::size_t n = 0; n < shifted.size(); ++n)
        if (shifted[n].empty() && ! columns[n].empty())
        {
            shifted[n] = columns[n];
            fine = static_cast<std::uint8_t>(fine | (1u << n));
        }
    return fine;
}

// The chain keeps its slot MIX encoder. The expanded panel gives all six encoders to the plug-in.
bool PluginFx::usesPanelKnobs(int slot) const
{
    return editorOf(slot, sh_.scene(), sh_.track()) &&
           (sh_.ctx.host == nullptr || ! gui::screens::isDeviceChain(sh_.ctx.host->current().id));
}

std::uint8_t PluginFx::columns(int slot, std::string_view mixKey, std::array<std::string_view, 6>& out,
                               std::array<std::string_view, 6>& shifted) const
{
    const bool open = usesPanelKnobs(slot);
    const auto& names = keyNames()[static_cast<std::size_t>(slot)];
    std::copy_n(names.begin(), out.size(), out.begin());
    shifted = {};
    const auto l = live(slot, sh_.scene(), sh_.track());
    if (l.controls != nullptr)
    {
        for (int i = base::kKnobs; i < kControls; ++i)
            if (l.controls->paramFor(encoderFor(i), true) != nullptr)
                shifted[static_cast<std::size_t>(encoderFor(i))] = names[static_cast<std::size_t>(i)];
    }
    if (! open)
    {
        if (l.controls != nullptr && l.controls->paramFor(base::kKnobs - 1, false) != nullptr)
            shifted.back() = out.back();
        out.back() = mixKey;
    }
    return shiftFallback(out, shifted);
}

std::uint32_t PluginFx::changes(int slot) const
{
    const auto l = live(slot, sh_.scene(), sh_.track());
    std::uint32_t h = 2166136261u;
    h = mix(h, l.generation);
    if (l.controls != nullptr)
    {
        h = mix(h, static_cast<std::uint64_t>(l.controls->pageIndex()));
        h = mix(h, static_cast<std::uint64_t>(l.controls->pageCount()));
        if (const auto* p = l.controls->page())
            for (auto id : p->params)
                h = mix(h, id);
    }
    h = mix(h, usesPanelKnobs(slot) ? 1u : 0u);
    return h;
}

// ---- the knob keys ----

int PluginFx::formatControl(const void* ctx, float v, char* buf, int size) noexcept
{
    if (buf == nullptr || size <= 0)
        return 0;
    buf[0] = '\0';
    const auto& k = *static_cast<const Key*>(ctx);
    const auto l = k.owner->live(k.slot, k.owner->sh_.scene(), k.owner->sh_.track());
    const auto* p = l.controls != nullptr ? l.controls->paramFor(encoderFor(k.control), k.control >= base::kKnobs) : nullptr;
    if (p == nullptr)
        return 0;
    try
    {
        const auto text = l.instance->valueText(p->id, static_cast<double>(v));
        const int n = std::snprintf(buf, static_cast<std::size_t>(size), "%s", text.c_str());
        return n < 0 ? 0 : (n < size ? n : size - 1);
    }
    catch (...)
    {
        return 0;
    }
}

const gui::ColumnSpec* PluginFx::spec(std::string_view key) const
{
    int slot = 0, control = 0;
    if (! parse(key, slot, control))
        return nullptr;
    const auto l = live(slot, sh_.scene(), sh_.track());
    const auto* p = l.controls != nullptr ? l.controls->paramFor(encoderFor(control), control >= base::kKnobs) : nullptr;
    if (p == nullptr)
        return nullptr; // an empty slot of the page: an empty column
    auto it = keys_.find(key);
    if (it == keys_.end())
        it = keys_.emplace(std::string(key), Key{}).first;
    auto& k = it->second;
    k.owner = this;
    k.slot = slot;
    k.control = control;
    k.label = p->name.empty() ? "PARAM " + std::to_string(control + 1) : p->name;
    auto& s = k.spec;
    s = gui::ColumnSpec{};
    s.label = k.label;
    s.kind = p->stepped() ? gui::ColumnSpec::Kind::Integer : gui::ColumnSpec::Kind::Continuous;
    s.minValue = static_cast<float>(p->minValue);
    s.maxValue = static_cast<float>(p->maxValue);
    const double range = p->maxValue - p->minValue;
    s.coarseStep = p->stepped() ? 1.0f : static_cast<float>(range / plugin::clap::RemoteControls::kDetentsPerRange);
    s.fineStep = p->stepped() ? 1.0f : static_cast<float>(range / kFineDetents);
    s.format = &formatControl;
    s.ctx = &k;
    return &s;
}

std::string_view PluginFx::motionKey(std::string_view key, std::uint16_t scope) const
{
    int slot = 0, control = 0, scene = 0, track = 0;
    if (! parse(key, slot, control))
        return {};
    const int unit = base::insertFxUnit(static_cast<base::FxSlot>(slot));
    if (unit < 0)
        return {}; // SEND and MASTER belong to no track
    sceneTrackOf(scope, scene, track);
    const auto l = live(slot, scene, track);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(encoderFor(control), control >= base::kKnobs) : nullptr;
    if (! assignable(p))
        return {};
    auto it = keys_.find(key);
    if (it == keys_.end())
        it = keys_.emplace(std::string(key), Key{}).first;
    auto& k = it->second;
    if (k.motionOf != l.instance || k.motionGeneration != l.generation || k.motionId != p->id)
    {
        k.motionKey = track::motionKey(*l.instance, unit, p->id);
        k.motionOf = l.instance;
        k.motionGeneration = l.generation;
        k.motionId = p->id;
    }
    return k.motionKey;
}

float PluginFx::get(std::string_view key, std::uint16_t scope) const
{
    int slot = 0, control = 0, scene = 0, track = 0;
    if (! parse(key, slot, control))
        return 0.0f;
    sceneTrackOf(scope, scene, track);
    const auto l = live(slot, scene, track);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(encoderFor(control), control >= base::kKnobs) : nullptr;
    return p != nullptr ? static_cast<float>(l.instance->value(p->id)) : 0.0f;
}

void PluginFx::set(std::string_view key, std::uint16_t scope, float value)
{
    int slot = 0, control = 0, scene = 0, track = 0;
    if (! parse(key, slot, control))
        return;
    sceneTrackOf(scope, scene, track);
    const auto l = live(slot, scene, track);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(encoderFor(control), control >= base::kKnobs) : nullptr;
    if (p == nullptr || p->readOnly())
        return;
    // The encoder's turn of the difference: one gesture (RemoteControls ends it after a pause), in fine detents.
    const double now = l.instance->value(p->id), range = p->maxValue - p->minValue;
    if (p->stepped())
        l.controls->turn(encoderFor(control), control >= base::kKnobs, static_cast<int>(std::lround(static_cast<double>(value) - now)), nowMs());
    else if (range > 0.0)
        l.controls->turn(encoderFor(control), control >= base::kKnobs,
                         static_cast<int>(std::lround((static_cast<double>(value) - now) * kFineDetents / range)),
                         nowMs(), true);
}

bool PluginFx::reset(std::string_view key, std::uint16_t scope)
{
    int slot = 0, control = 0, scene = 0, track = 0;
    if (! parse(key, slot, control))
        return false;
    sceneTrackOf(scope, scene, track);
    const auto l = live(slot, scene, track);
    return l.controls != nullptr && l.controls->reset(encoderFor(control), control >= base::kKnobs);
}

// ---- SELECT EFFECT PLUGIN ----

const gui::popups::FxPluginSelectView* PluginFx::fillSelect(bool scan)
{
    auto* host = sh_.ctx.plugins;
    if (host == nullptr)
        return nullptr;
    if (scan)
        host->requestScan();
    if (host->scanGeneration() != generation_)
    {
        generation_ = host->scanGeneration();
        owned_.clear();
        if (const auto* scanner = host->scanner())
            for (const auto& f : scanner->files())
            {
                if (! f.blocked.empty())
                    continue;
                for (const auto& p : f.plugins)
                {
                    if (! p.usable() || ! p.info.effect || ! declaresEffect(p.info.features))
                        continue;
                    if (std::any_of(owned_.begin(), owned_.end(), [&](const Owned& o) { return o.id == p.info.id; }))
                        continue; // the first binary that has it, as the scanner's plugin() lookup
                    owned_.push_back({p.info.id, p.info.name.empty() ? p.info.id : p.info.name, p.info.vendor,
                                      p.info.id.starts_with(plugin::lv2::kIdPrefix) ? f.path : std::string {}});
                }
            }
        std::stable_sort(owned_.begin(), owned_.end(),
                         [](const Owned& a, const Owned& b) { return lessNoCase(a.name, b.name); });
        choices_.clear();
        for (const auto& o : owned_)
            choices_.push_back({o.id, o.name, o.vendor, pluginFormat(o.id)});
    }
    select_.plugins = choices_;
    select_.scanning = host->scanning();
    select_.scanned = host->scanned();
    select_.folder = host->installFolder();
    for (int s = 0; s < base::kFxSlotCount; ++s)
    {
        const auto& fx = domain::fxSlotOf(sh_.project(), s, sh_.scene(), sh_.track());
        auto& cur = select_.current[static_cast<std::size_t>(s)];
        cur = -1;
        if (fx.type == model::EffectType::Plugin)
            for (std::size_t i = 0; i < owned_.size(); ++i)
                if (owned_[i].id == fx.plugin.id)
                    cur = static_cast<int>(i);
    }
    return &select_;
}

bool PluginFx::choose(const gui::UiCommand& c)
{
    if (! base::validFxSlot(c.a))
        return false;
    const int slot = c.a;
    int scene = 0, track = 0;
    sceneTrackOf(c.b, scene, track);
    if (c.c >= static_cast<int>(owned_.size()))
        return false;
    const std::string id = c.c < 0 ? std::string{} : owned_[static_cast<std::size_t>(c.c)].id;
    const auto& current = domain::fxSlotOf(sh_.project(), slot, scene, track);
    const bool assigned = current.type == model::EffectType::Plugin && ! current.plugin.id.empty();
    if (c.c < 0 && ! assigned)
        return false;
    if (auto* host = sh_.ctx.plugins; host != nullptr)
    {
        if (! id.empty() && (! assigned || current.plugin.id != id))
            if (auto allowed = host->checkSelection(scene, assigned); ! allowed)
            {
                sh_.toast(allowed.error().message);
                return false;
            }
        if (current.plugin.id != id)
            host->keepFxState(scene, slot, track); // the one leaving: its turns go into the step undo brings back
    }
    if (c.c < 0)
        return domain::selectFxPlugin(sh_.bus(), slot, scene, track, {}, {}, {});
    const auto& o = owned_[static_cast<std::size_t>(c.c)];
    return domain::selectFxPlugin(sh_.bus(), slot, scene, track, o.id, o.name, o.path);
}

// ---- fx.plugin ----

bool PluginFx::editorOpen() const
{
    if (editor_.scene < 0)
        return false;
    const auto l = live(editor_.slot, editor_.scene, editor_.track);
    return l.screen != nullptr && l.generation == editor_.generation && l.screen->isOpen();
}

void PluginFx::closeEditor()
{
    if (editorOpen())
        live(editor_.slot, editor_.scene, editor_.track).screen->close();
    editor_ = {};
}

gui::PresetSource* PluginFx::presets(int s)
{
    auto* host = sh_.ctx.plugins;
    if (host == nullptr || ! base::validFxSlot(s))
        return nullptr;
    auto& p = presets_[static_cast<std::size_t>(s)];
    if (p == nullptr)
        p = std::make_unique<PresetSource>(host->presets(),
                                           [this, host, s] { return host->presetFxSlot(sh_.scene(), s, sh_.track()); });
    return p.get();
}

const gui::screens::FxPluginView* PluginFx::fillView()
{
    if (sh_.ctx.plugins == nullptr)
        return nullptr;
    const int scene = sh_.scene(), track = sh_.track();
    std::uint32_t h = 2166136261u;
    const auto* platform = sh_.ctx.platform;
    view_.centerCanvas = platform != nullptr && platform->caps().pointer;
    view_.pixels = nullptr;
    view_.width = view_.height = view_.stride = 0;
    view_.serial = 0;
    view_.image = {};
    for (int s = 0; s < base::kFxSlotCount; ++s)
    {
        auto& v = view_.slots[static_cast<std::size_t>(s)];
        v = {};
        v.presets.source = presets(s);
        const auto& fx = domain::fxSlotOf(sh_.project(), s, scene, track);
        if (fx.type != model::EffectType::Plugin || fx.plugin.id.empty())
            continue;
        const auto l = live(s, scene, track);
        auto& name = names_[static_cast<std::size_t>(s)];
        name = gui::pluginName(fx.plugin.id, l.instance != nullptr ? l.instance->info().name : fx.plugin.name);
        ids_[static_cast<std::size_t>(s)] = fx.plugin.id; // the view's own copy: an undo can replace the project
        v.id = ids_[static_cast<std::size_t>(s)];
        v.format = pluginFormat(v.id);
        v.name = name;
        v.loaded = l.instance != nullptr;
        v.screen = l.screen != nullptr && l.screen->available();
        v.editor = editorOf(s, scene, track);
        if (l.controls != nullptr && l.controls->page() != nullptr)
        {
            pages_[static_cast<std::size_t>(s)] = l.controls->page()->name;
            v.page = pages_[static_cast<std::size_t>(s)];
            v.pageIndex = l.controls->pageIndex();
            v.pageCount = l.controls->pageCount();
        }
        if (v.editor && l.screen != nullptr)
        {
            view_.pixels = l.screen->pixels();
            view_.width = l.screen->width();
            view_.height = l.screen->height();
            view_.stride = l.screen->stride();
            view_.serial = l.screen->serial();
            view_.image.pixels = l.screen->pixels();
            view_.image.width = l.screen->width();
            view_.image.height = l.screen->height();
            view_.image.stride = l.screen->stride();
            view_.image.serial = imageSerial_;
            view_.image.dirty = imageDirty_;
        }
        h = mix(h, std::hash<std::string_view>{}(v.id));
        h = mix(h, std::hash<std::string>{}(name));
        h = mix(h, static_cast<std::uint64_t>(v.loaded) | static_cast<std::uint64_t>(v.screen) << 1 |
                       static_cast<std::uint64_t>(v.editor) << 2);
        h = mix(h, std::hash<std::string>{}(pages_[static_cast<std::size_t>(s)]));
        h = mix(h, static_cast<std::uint64_t>(v.pageIndex) << 16 | static_cast<std::uint64_t>(v.pageCount));
        h = mix(h, changes(s));
    }
    view_.changes = mix(h, static_cast<std::uint64_t>(scene << 4 | track));
    return &view_;
}

bool PluginFx::editor(const gui::UiCommand& c)
{
    if (! base::validFxSlot(c.a))
        return false;
    const int slot = c.a;
    int scene = 0, track = 0;
    sceneTrackOf(c.b, scene, track);
    if (c.c == 0)
    {
        if (editorOf(slot, scene, track))
            closeEditor();
        return true;
    }
    closeEditor(); // one at a time
    const auto l = live(slot, scene, track);
    if (l.screen == nullptr || ! l.screen->available() || ! l.screen->open())
        return false;
    editor_ = {scene, track, slot, l.generation};
    imageSerial_ += 2; // what shows next is drawn and uploaded whole
    imageDirty_.clear();
    return true;
}

bool PluginFx::page(const gui::UiCommand& c)
{
    int scene = 0, track = 0;
    sceneTrackOf(c.b, scene, track);
    if (! base::validFxSlot(c.a))
        return false;
    const auto l = live(c.a, scene, track);
    if (l.controls == nullptr || l.controls->pageCount() == 0)
        return false;
    const int n = l.controls->pageCount();
    return l.controls->selectPage(((l.controls->pageIndex() + c.c) % n + n) % n);
}

PluginFx::TouchOrigin PluginFx::touchOrigin() const
{
    auto* host = sh_.ctx.host;
    return host ? TouchOrigin{host->current().id, host->state().popupSerial} : TouchOrigin{};
}

bool PluginFx::touchInterrupted(TouchOrigin origin) const
{
    return origin != touchOrigin() || (sh_.ctx.host && sh_.ctx.host->popupOpen()) || sh_.screenBlank();
}

bool PluginFx::touch(const gui::UiCommand& c)
{
    if (! editorOf(editor_.slot, sh_.scene(), sh_.track()))
        return false;
    const auto l = live(editor_.slot, editor_.scene, editor_.track);
    if (c.a == SIXTEEN_TOUCH_DOWN)
        editorTouchOrigin_ = touchOrigin();
    if (touchInterrupted(editorTouchOrigin_))
    {
        l.screen->releaseTouch();
        return false;
    }
    const bool used = l.screen->touch(c.a, c.b, c.c);
    l.controls->syncScreenBank(); // a /1 plug-in may name other knobs after an input
    return used;
}

bool PluginFx::selector(const gui::UiCommand& c)
{
    if (! editorOpen())
        return false;
    const auto l = live(editor_.slot, editor_.scene, editor_.track);
    const bool used = c.a == 0 ? l.screen->selectorTurn(c.b) : l.screen->selectorPush();
    l.controls->syncScreenBank();
    return used;
}

void PluginFx::frame(double now)
{
    if (editor_.scene < 0 && padGesture_.target.slot < 0)
        return;
    auto* host = sh_.ctx.host;
    const bool padPage = host && gui::screens::isDeviceXy(host->current().id);
    if (padGesture_.target.slot >= 0 && (touchInterrupted(padGesture_.origin) || ! xyInstance(padGesture_.target)))
        endPadGesture();
    if (editor_.scene < 0)
        return;
    const auto slot = static_cast<base::FxSlot>(editor_.slot);
    const bool rackEditor = host && gui::screens::showsRackSlot(host->current().id) && host->state().rackSlot == slot;
    if ((host != nullptr && ! rackEditor && host->current().id != base::effectSlotPage(slot)) ||
        editor_.scene != sh_.scene() ||
        (base::insertFxUnit(static_cast<base::FxSlot>(editor_.slot)) >= 0 && editor_.track != sh_.track()))
    {
        closeEditor();
        return;
    }
    if (! editorOpen())
    {
        // A preset load put a new instance in the slot: its screen opens in the old one's place. Else the slot was
        // taken down (its scene left the window, unmounted): nothing to close.
        const auto l = live(editor_.slot, editor_.scene, editor_.track);
        if (l.screen == nullptr || l.generation == editor_.generation || ! l.screen->available() || ! l.screen->open())
        {
            editor_ = {};
            return;
        }
        editor_.generation = l.generation;
        imageSerial_ += 2; // drawn and uploaded whole
        imageDirty_.clear();
    }
    auto* screen = live(editor_.slot, editor_.scene, editor_.track).screen;
    if (screen->touchHeld() && touchInterrupted(editorTouchOrigin_))
        screen->releaseTouch();
    if (padPage || sh_.screenBlank())
        return;
    const auto d = screen->frame(static_cast<std::uint32_t>(now), sh_.ctx.plugins->audioLoadHigh());
    if (d.empty())
        return;
    imageDirty_.clear(); // what this render changed: the image's next serial uploads only these
    for (const auto& r : d)
        imageDirty_.push_back({static_cast<std::uint16_t>(r.x), static_cast<std::uint16_t>(r.y), r.width, r.height});
    ++imageSerial_;
}

void PluginFx::registerWith(UiRouter& r)
{
    r.addValues(this);
    r.addView("fx.plugin.xy", [this] { return static_cast<const void*>(&xyView_); });
    r.addView("fx.pluginSelect", [this] { return static_cast<const void*>(fillSelect(true)); });
    r.addView("fx.pluginSelect.peek", [this] { return static_cast<const void*>(fillSelect(false)); });
    r.addView("fx.plugin", [this] { return static_cast<const void*>(fillView()); });
    r.addCommand("fx.pluginSelect", [this](const gui::UiCommand& c) { return choose(c); });
    r.addCommand("fx.plugin.editor", [this](const gui::UiCommand& c) { return editor(c); });
    r.addCommand("fx.plugin.page", [this](const gui::UiCommand& c) { return page(c); });
    r.addCommand("fx.plugin.touch", [this](const gui::UiCommand& c) { return touch(c); });
    r.addCommand("fx.plugin.selector", [this](const gui::UiCommand& c) { return selector(c); });
    r.addFrame([this](double now) { frame(now); });
}
} // namespace app::track
