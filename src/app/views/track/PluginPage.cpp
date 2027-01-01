// The PLUGIN page and a PLUGIN track's encoders (freesp16 PR #16's OPEN UI; plan §10.2): view "plugin.page" (the
// selected track's plug-in in the current scene, gui/screens/plugin/PluginView.h) and the commands of
// gui/screens/plugin/Commands.md, over the live instance app/PluginHost holds for that slot: its parameters through
// clap::RemoteControls (the plug-in's pages of 8, an org.sixteen.screen/1 plug-in's knob bank, or the host's pages of
// six; edit gestures), its org.sixteen.screen/2 or /1 canvas through clap::PluginScreen (open while the page is shown,
// rendered in the frame hook when due; the view hands over the pixels, a serial and the rectangles that changed). The
// part holds a reference to the instance it follows (PluginInstrument::retain), so its controls and canvas never
// outlive it, and lets go when the slot's instance changes (another track or scene, SELECT PLUGIN, a restart of the
// slot, the scene leaving the engine's window). Message thread.
//
// PRESETS: the view "plugin.presets" (gui/screens/plugin/PluginPresets.h) is a source over app/PluginPresets for the
// selected track's plug-in in the current scene; a list binds what follows (a load, a save) to the plug-in it listed.
#include "app/PluginHost.h"
#include "app/PluginPresets.h"
#include "app/SampleHost.h"
#include "app/views/track/PluginParam.h"
#include "app/views/track/PluginSteps.h"
#include "app/views/track/SlinkReader.h"
#include "app/views/track/TrackShared.h"

#include "domain/PluginState.h"
#include "gui/core/PluginLabel.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "gui/screens/plugin/PluginView.h"
#include "model/Project.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "surface/ShellPort.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
using gui::screens::PluginPageView;
using Status = PluginPageView::Status;
constexpr int kSlots = PluginPageView::kSlots;
static_assert(kSlots == plugin::clap::RemoteControls::kSlots);

struct Page
{
    explicit Page(Shared& s) : sh(s) { dirty.reserve(SIXTEEN_SCREEN_MAX_DIRTY); }
    ~Page() { drop(); }
    Page(const Page&) = delete;
    Page& operator= (const Page&) = delete;

    Shared& sh;
    plugin::adapters::PluginInstrument* node = nullptr; // retained while followed
    std::unique_ptr<plugin::clap::RemoteControls> controls;
    std::unique_ptr<plugin::clap::PluginScreen> screen;
    PluginSteps steps {sh, [this] { return node != nullptr && liveNode() == node; }};
    bool shown = false; // the PLUGIN page is on screen (plugin.screen)
    std::uint32_t nowMs = 0, restarts = 0, paramsSeen = 0;
    int pageSeen = -1, pagesSeen = -1;
    std::array<clap_id, kSlots> idsSeen {};
    bool textsValid = false;
    std::uint64_t serial = 0, changes = 1;
    std::vector<gui::ImageRect> dirty;
    std::array<std::string, kSlots + 2> names, values, motionKeys;
    std::array<std::string, 2> pinsSeen;
    std::string name, vendor, pageName;
    PluginPageView view;

    plugin::adapters::PluginInstrument* liveNode() const
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        const auto& t = sh.project().scenes[sh.scene()].tracks[sh.track()];
        if (t.type != model::TrackType::Plugin || t.isFrozen() || ! host->tracks().live(sh.scene(), sh.track()))
            return nullptr;
        auto* live = host->tracks().node(sh.scene(), sh.track());
        return live && live->instance().info().id == t.plugin.id ? live : nullptr;
    }

    // The plug-in asked for a file: BROWSE opens for it. The choice belongs to this instance and ends with it.
    void openSampleMenu()
    {
        auto request = node->instance().sampleMenu().take();
        if (! request)
            return;
        sh.endPick();
        SamplePick pick;
        pick.label = std::move(request->label);
        const auto* samples = sh.ctx.samples;
        std::filesystem::path current;
        if (! request->current.empty()) // in the library, also when the project's copy of it plays
            current = plugin::clap::sharedFolderOf(node->instance().info().path) / plugin::clap::originalOf(request->current);
        pick.current = samples != nullptr ? samples->pathInLibrary(current) : current;
        pick.types = std::move(request->types);
        pick.load = [this, samples](const std::filesystem::path& file, std::string& why)
        {
            const auto kept = samples != nullptr ? samples->pathOnStick(file) : file;
            return node != nullptr && node->instance().sampleMenu().load(kept.string(), why);
        };
        pick.closed = [this]
        {
            if (node != nullptr)
                node->instance().sampleMenu().close();
        };
        sh.pick = std::move(pick);
        if (sh.ctx.host == nullptr || ! sh.ctx.host->open("plugin.browse"))
            sh.endPick();
    }

    surface::StepFocus lamps;
    const surface::StepFocus* stepFocus()
    {
        if (! shown || ! screen || ! screen->isOpen() || ! node || liveNode() != node)
            return nullptr;
        auto& inst = node->instance();
        sixteen_step_focus_t part {};
        if (! inst.steps().focus(part))
            return nullptr;
        const auto lights = steps.lights(part, inst.takesTranspose());
        lamps = {static_cast<int>(part.colour), lights.hits, lights.selection};
        return &lamps;
    }

    void offerSteps()
    {
        if (shown)
            steps.opened();
        node->instance().steps().offer(shown ? &steps : nullptr);
    }

    void drop()
    {
        if (node == nullptr)
            return;
        node->instance().steps().offer(nullptr);
        node->instance().sampleMenu().offer(false);
        node->instance().sampleMenu().close(); // (the router may outlive `sh`: a pick is ended in follow())
        screen.reset();   // closes the canvas while the instance is whole
        controls.reset(); // ends open gestures
        node->release();
        node = nullptr;
        serial += 2; // what shows next is drawn and uploaded whole
        dirty.clear();
        textsValid = false;
        ++changes;
    }

    void follow()
    {
        auto* now = liveNode();
        if (now == node)
            return;
        if (node != nullptr)
            sh.endPick(); // the plug-in it was for goes
        drop();
        if (now == nullptr)
            return;
        now->retain();
        node = now;
        auto& inst = node->instance();
        controls = std::make_unique<plugin::clap::RemoteControls>(inst);
        screen = std::make_unique<plugin::clap::PluginScreen>(inst);
        restarts = inst.restarts();
        inst.sampleMenu().offer(shown); // first: opening its page may ask
        offerSteps();
        if (shown)
            screen->open();
        ++changes;
    }

    void frame(double ms)
    {
        nowMs = static_cast<std::uint32_t>(static_cast<std::uint64_t>(std::max(0.0, ms)));
        follow();
        if (node == nullptr)
            return;
        if (const auto r = node->instance().restarts(); r != restarts) // ports or parameters may have changed
        {
            restarts = r;
            controls->refresh();
            textsValid = false;
        }
        openSampleMenu();
        node->instance().steps().frame(); // before it draws them
        controls->idle(nowMs); // gestures that paused end; the plug-in's page changes
        if (! screen->isOpen() || sh.screenBlank()) // (blanked: what it asks for renders when the screen wakes)
            return;
        // Keep input and gestures live above. Only the canvas follows the measured audio load.
        const auto d = screen->frame(nowMs, sh.ctx.plugins->audioLoadHigh());
        if (d.empty())
            return;
        dirty.clear();
        for (const auto& r : d)
            dirty.push_back({static_cast<std::uint16_t>(r.x), static_cast<std::uint16_t>(r.y), r.width, r.height});
        ++serial;
    }

    gui::screens::PluginParamView parameter(clap_id id, std::size_t i)
    {
        const auto& inst = node->instance();
        const auto* p = id != CLAP_INVALID_ID ? inst.param(id) : nullptr;
        if (p == nullptr || p->hidden())
            return {};
        const double v = inst.value(id), range = p->maxValue - p->minValue;
        names[i] = p->name.empty() ? std::string("?") : p->name;
        values[i] = inst.valueText(id, v);
        gui::screens::PluginParamView slot;
        slot.name = names[i];
        slot.value = values[i];
        slot.norm = range > 0 ? static_cast<float>(std::clamp((v - p->minValue) / range, 0.0, 1.0)) : 0.0f;
        slot.id = id;
        slot.stepped = p->stepped();
        slot.bipolar = p->minValue < 0 && p->maxValue > 0;
        motionKeys[i] = motionKey(inst, -1, id);
        slot.motionKey = motionKeys[i];
        return slot;
    }

    void homeParameters()
    {
        const auto& inst = node->instance();
        const auto& recent = inst.recentParams();
        auto ids = recent.ids;
        std::array<bool, 2> pinned{};
        for (std::size_t i = 0; i < ids.size(); ++i)
        {
            const auto id = parameterId(inst, pinsSeen[i]);
            if (assignable(inst.param(id)) && ! (i == 1 && pinned[0] && id == ids[0]))
            {
                ids[i] = id;
                pinned[i] = true;
            }
        }
        // A single free encoder follows the latest edit other than the pinned parameter.
        if (pinned[0] != pinned[1])
        {
            const std::size_t fixed = pinned[0] ? 0 : 1;
            const auto latest = recent.ids[recent.newest];
            ids[1 - fixed] = latest != ids[fixed] ? latest : recent.ids[1 - recent.newest];
        }
        for (std::size_t i = 0; i < ids.size(); ++i)
        {
            auto& slot = view.home[i];
            slot = assignable(inst.param(ids[i])) ? parameter(ids[i], kSlots + i) : gui::screens::PluginParamView{};
            slot.pinned = pinned[i];
        }
    }

    // The slots' names and value texts, again when a value, the page or its parameters changed.
    void texts(const std::array<std::string, 2>& pins)
    {
        auto& inst = node->instance();
        const auto* page = controls->page();
        std::array<clap_id, kSlots> ids {};
        ids.fill(CLAP_INVALID_ID);
        if (page != nullptr)
            ids = page->params;
        if (textsValid && inst.paramsChanged() == paramsSeen && controls->pageIndex() == pageSeen &&
            controls->pageCount() == pagesSeen && ids == idsSeen && pins == pinsSeen)
            return;
        textsValid = true;
        paramsSeen = inst.paramsChanged();
        pageSeen = controls->pageIndex();
        pagesSeen = controls->pageCount();
        idsSeen = ids;
        pinsSeen = pins;
        pageName = page != nullptr ? page->name : std::string {};
        view.shiftSlots = false;
        for (int k = 0; k < kSlots; ++k)
        {
            const auto i = static_cast<std::size_t>(k);
            view.slots[i] = parameter(ids[i], i);
            if (k >= base::kKnobs && ! view.slots[i].name.empty())
                view.shiftSlots = true;
        }
        homeParameters();
        ++changes;
    }

    const PluginPageView* fill()
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        follow();
        const auto& track =
            sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(sh.track())];
        const bool chosen = track.type == model::TrackType::Plugin && ! track.plugin.id.empty();
        Status status = Status::None;
        const bool refused = node != nullptr && node->instance().startRefused(); // mounted, but it would not start
        if (chosen && node != nullptr && ! refused)
            status = Status::Live;
        else if (chosen && refused)
            status = Status::Missing;
        else if (chosen)
            status = ! host->scanned() || host->scanning() ||
                             (host->tracks().mounted(sh.scene(), sh.track()) &&
                              ! host->tracks().failed(sh.scene(), sh.track()))
                         ? Status::Loading
                         : Status::Missing;
        if (status != view.status)
            ++changes;
        view.status = status;
        view.slink = status == Status::Live && node->instance().info().id == slink::kId;
        view.error = {};
        if (status == Status::Missing)
            view.error = host->scanner() != nullptr && host->scanner()->plugin(track.plugin.id) != nullptr
                             ? std::string_view("COULD NOT START")
                             : std::string_view("NOT INSTALLED");
        if (node != nullptr)
        {
            const auto& info = node->instance().info();
            const auto shownName = gui::pluginName(info.id, info.name);
            const auto shownVendor = gui::pluginCredit(info.id, info.vendor);
            if (name != shownName || vendor != shownVendor)
            {
                name = shownName;
                vendor = shownVendor;
                ++changes;
            }
            // An instrument has a main input only when it asked for the live one (plugin::clap::Instance).
            if (const bool hears = node->instance().ports().mainIn >= 0; hears != view.lineIn)
            {
                view.lineIn = hears;
                ++changes;
            }
            texts(track.plugin.homePins);
            view.page = controls->pageIndex();
            view.pages = controls->pageCount();
            view.pageName = pageName;
            view.hasScreen = screen->available();
            view.screenOpen = screen->isOpen();
        }
        else
        {
            const auto shownName = gui::pluginName(track.plugin.id, track.plugin.name);
            if (name != shownName || ! vendor.empty())
            {
                name = shownName;
                vendor.clear();
                ++changes;
            }
            view.page = view.pages = 0;
            view.pageName = {};
            view.slots = {};
            view.home = {};
            view.shiftSlots = view.hasScreen = view.screenOpen = view.lineIn = false;
        }
        view.name = name;
        view.vendor = vendor;
        view.screen = {};
        if (view.screenOpen)
            view.screen = {screen->pixels(), screen->width(), screen->height(), screen->stride(), serial, dirty};
        view.changes = changes;
        return &view;
    }

    bool homeCommand(const gui::UiCommand& c)
    {
        if (c.a < 0 || c.a >= static_cast<int>(view.home.size()))
            return false;
        const auto& inst = node->instance();
        texts(sh.project().scenes[sh.scene()].tracks[sh.track()].plugin.homePins);
        const auto& slot = view.home[c.a];
        if (slot.id == CLAP_INVALID_ID)
            return false;
        if (c.id == "plugin.home.turn")
            return controls->turnParam(gui::screens::kFirstHomePluginKnob + c.a, slot.id, c.b, nowMs, c.c != 0);
        if (c.id == "plugin.home.reset")
            return controls->resetParam(slot.id);
        if (c.id != "plugin.home.pin" || slot.id != static_cast<clap_id>(c.b))
            return false;
        std::string key;
        if (! slot.pinned)
        {
            const auto* desc = inst.lv2Description();
            key = desc ? std::string(portSymbol(*desc, slot.id)) : std::to_string(slot.id);
            if (key.empty())
                return false;
        }
        return domain::plugins::setHomePin(sh.bus(), sh.scene(), sh.track(), c.a, std::move(key));
    }

    bool command(const gui::UiCommand& c)
    {
        follow();
        if (c.id == "plugin.screen")
        {
            shown = c.a != 0;
            if (node != nullptr)
            {
                node->instance().sampleMenu().offer(shown);
                offerSteps();
            }
            if (screen != nullptr && shown && ! screen->isOpen())
                screen->open();
            else if (screen != nullptr && ! shown)
                screen->close();
            serial += 2;
            dirty.clear();
            ++changes;
            return true;
        }
        if (node == nullptr)
            return false; // nothing runs on the selected track
        if (c.id.starts_with("plugin.home."))
            return homeCommand(c);
        if (c.id == "plugin.toggleStep")
        {
            sixteen_step_focus_t part {};
            auto& inst = node->instance();
            return shown && screen && screen->isOpen() && node == liveNode() && inst.steps().focus(part) &&
                   steps.toggle(part, inst.takesTranspose(), c.a, c.b);
        }
        if (c.id == "plugin.reset")
            return controls->reset(c.a, c.c != 0, true);
        if (c.id == "plugin.turn")
        {
            const int knob = c.a;
            const bool shift = (c.c & 1) != 0;
            if (shift && controls->paramFor(knob, true) != nullptr)
                return controls->turn(knob, true, c.b, nowMs); // SHIFT: slots 7–8
            return controls->turn(knob, false, c.b, nowMs, shift);
        }
        if (c.id == "plugin.page")
        {
            const int to = std::clamp(controls->pageIndex() + c.a, 0, std::max(0, controls->pageCount() - 1));
            if (to == controls->pageIndex() || ! controls->selectPage(to))
                return false;
            ++changes;
            return true;
        }
        if (! screen->isOpen())
            return false;
        bool used = false;
        if (c.id == "plugin.touch")
            used = screen->touch(c.a, c.b, c.c);
        else if (c.id == "plugin.selector")
            used = screen->selectorTurn(c.a);
        else if (c.id == "plugin.push")
            used = screen->selectorPush();
        controls->syncScreenBank(); // an org.sixteen.screen/1 plug-in may name other encoders' parameters now
        return used;
    }
};

// The PRESETS source of the selected track's instrument (PluginHost::presetSlot), made with the host.
struct Presets
{
    explicit Presets(Shared& s) : sh(s) {}
    Shared& sh;
    std::unique_ptr<PresetSource> source;
    gui::screens::PluginPresetsView view;

    const gui::screens::PluginPresetsView* fill()
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        if (source == nullptr)
        {
            source = std::make_unique<PresetSource>(host->presets(),
                                                    [this, host] { return host->presetSlot(sh.scene(), sh.track()); });
            view.source = source.get();
        }
        return &view;
    }
};
} // namespace

void registerPluginPage(UiRouter& r, Shared& sh)
{
    auto presets = std::make_shared<Presets>(sh);
    r.addView("plugin.presets", [presets] { return static_cast<const void*>(presets->fill()); });
    auto part = std::make_shared<Page>(sh);
    r.addCommand("plugin.slinkExport",
                 [&sh](const gui::UiCommand&)
                 {
                     exportSlink(sh);
                     return true;
                 });
    r.addView("plugin.stepFocus", [part] { return static_cast<const void*>(part->stepFocus()); });
    r.addView("plugin.page", [part] { return static_cast<const void*>(part->fill()); });
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
    for (const char* id :
         {"plugin.screen", "plugin.toggleStep", "plugin.turn", "plugin.reset", "plugin.page", "plugin.touch",
          "plugin.selector", "plugin.push", "plugin.home.turn", "plugin.home.pin", "plugin.home.reset"})
        r.addCommand(id, [part](const gui::UiCommand& c) { return part->command(c); });
}
} // namespace app::track
