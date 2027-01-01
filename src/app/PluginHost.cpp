#include "app/PluginHost.h"

#include "app/Document.h"
#include "app/views/track/PluginParam.h"
#include "base/FxSlot.h"

#include "base/Log.h"
#include "base/Sha256.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "domain/FxEdits.h"
#include "domain/ParamReferences.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/PluginLabel.h"
#include "model/DrumPads.h"
#include "model/PluginMotion.h"
#include "model/PluginStates.h"
#include "model/Project.h"
#include "plugin/clap/Presets.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginRef.h"
#include "plugin/lv2/Metadata.h"
#include "plugin/scan/SearchFolder.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <thread>

namespace app
{
namespace
{
std::unique_ptr<plugin::scan::Scanner> runScan(const plugin::scan::ScanOptions& options,
                                               const std::vector<std::string>& dirs, const std::vector<std::string>& lv2Paths)
{
    const auto start = base::os::monotonicNs();
    auto s = std::make_unique<plugin::scan::Scanner>(options);
    const bool loaded = ! options.cacheFile.empty() && s->loadCache();
    const auto cachedFiles = s->files().size();
    s->scanAll(dirs);
    // scanAll rebuilds search order. Only additions, changes and removals need a new cache and a USB sync.
    const bool unchanged = loaded && cachedFiles == s->files().size() &&
                           std::ranges::all_of(s->files(), &plugin::scan::ScannedFile::fromCache);
    if (! options.cacheFile.empty() && ! unchanged)
        if (auto saved = s->saveCache(); ! saved)
            APP_LOG_WARN("plugin", "scan cache: %s", saved.error().message.c_str());
    s->scanLv2(lv2Paths); // re-read manifests; keep the CLAP binary cache as it was
    std::size_t usable = 0;
    for (const auto& f : s->files())
        if (f.blocked.empty())
            for (const auto& p : f.plugins)
                usable += p.usable() ? 1 : 0;
    APP_LOG_INFO("plugin", "scan: %zu binaries, %zu plug-ins usable, %zu CLAP probes in %.1f ms",
                 s->files().size(), usable, s->probesRun(), static_cast<double>(base::os::monotonicNs() - start) / 1e6);
    return s;
}
} // namespace

PluginHost::PluginHost(plugin::clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                       edit::CommandBus& bus, BundleDir bundle, Options options)
    : bus_(bus), registry_(registry), bundle_(std::move(bundle)), opt_(std::move(options)),
      tracks_(registry, bridge, sampleRate), presets_(opt_.presetsFolder), fx_(registry, bridge, sampleRate),
      project_(bus.generation())
{
    const plugin::host::BringUp bringUp {opt_.warmUpBlocks};
    tracks_.setBringUp(bringUp);
    fx_.setBringUp(bringUp);
    if (opt_.pacedLoading)
        loader_ = std::make_unique<plugin::clap::LibraryLoader>(registry_, opt_.pace, opt_.threads);
    if (opt_.sessionFolder.empty()) // tools and tests without one: a folder of this process in the temp directory
        opt_.sessionFolder = (std::filesystem::path(base::os::tempDirectory()) /
                              ("driftos-plugin-session-" + std::to_string(base::os::processId())))
                                 .string();
    bus_.setBeforeHistory([this](const edit::Command& step) {
        // Record the current sound before a whole track or scene moves into the opposite history stack.
        edit::ChangeSet replaced;
        edit::collectExchanged(step, replaced);
        for (const auto& change : replaced.structural())
        {
            if (change.kind != edit::Structure::Scene && change.kind != edit::Structure::Track)
                continue;
            plugin::host::StatePlace place {.scene = change.scope.scene.value()};
            if (change.kind == edit::Structure::Track)
                place.track = change.scope.track.value();
            if (const auto saved = saveForEdit(place); ! saved)
            {
                if (notice_)
                    notice_(saved.error().message);
                return false;
            }
        }
        return true;
    });
    bus_.setInstrumentCheck(
        [this](const edit::InstrumentTracks& thaws)
        {
            thawWarning_.clear();
            ++instrumentChecks_;
            int live = 0; // instruments the edit brings in the scenes checked so far that are playing or queued
            for (int s = 0; s < base::kScenes; ++s)
            {
                const bool window = s == currentScene_ || s == queuedScene_; // its instruments go live with the edit
                int pending = 0;
                for (auto mask = thaws.masks[s]; mask; mask &= mask - 1)
                {
                    const int t = __builtin_ctz(mask);
                    const auto& track = bus_.project().scenes[s].tracks[t];
                    if (track.type != model::TrackType::Plugin || track.isFrozen() || track.plugin.id.empty())
                        ++pending;
                    if (auto result = canThaw(s, t, pending, thaws.incoming[s][t], thaws.history, window ? live : 0);
                        ! result)
                    {
                        lastError_ = result.error().message;
                        if (notice_)
                            notice_(lastError_);
                        return false;
                    }
                }
                if (window)
                    live += pending;
            }
            if (notice_ && ! thawWarning_.empty())
                notice_(thawWarning_);
            return true;
        });
}

bool PluginHost::sameProject()
{
    if (bus_.generation() == project_)
        return true;
    held_.clear(); // the project before's (never saved): it went with it
    return false;
}

// What was last read of the instrument at a place.
struct PluginHost::TrackInstrument
{
    std::string plugin;                           // the plug-in at that place when it was last looked at
    bool announce = false;                        // the player just chose it: say so when it hears LINE IN
    bool wantsPads = false;                       // the player chose it, and no names have reached the pads yet
    bool leftAlone = false;                       // the pads were on something else when its names went: they stay there
    const plugin::clap::Instance* read = nullptr; // the instance and the reading `map` is from
    std::uint32_t serial = 0;
    model::MidiScale map;
};

PluginHost::~PluginHost()
{
    bus_.setBeforeHistory({});
    bus_.setInstrumentCheck({});
    if (worker_.joinable())
        worker_.join();
}

std::filesystem::path PluginHost::bundleStore() const
{
    const auto b = bundle_ ? bundle_() : std::filesystem::path{};
    return b.empty() ? b : b / "plugins";
}

bool PluginHost::audioLoadHigh() const
{
    constexpr float kRedrawLoadThreshold = 0.8f; // start reducing UI work before the audio period is full
    return opt_.audioLoad && opt_.audioLoad() >= kRedrawLoadThreshold;
}

base::Result<void> PluginHost::checkSelection(int scene, bool replacing, int requested, int alsoActive) const
{
    using R = base::Result<void>;
    if (opt_.dspCeiling > 0.0f && opt_.audioLoad)
    {
        const float load = opt_.audioLoad();
        if (std::isfinite(load) && load >= opt_.dspCeiling)
            return R::failure("Audio DSP budget reached");
    }
    if (replacing || opt_.maxActive <= 0 || scene < 0 || scene >= base::kScenes)
        return {};
    // Include both the live window (including ring-out) and the target scene's saved slots. Loading a
    // plug-in into a scene that is not playing should still respect the count when it switches in.
    int active = 0, assigned = 0;
    const auto& project = bus_.project();
    for (int s = 0; s < base::kScenes; ++s)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            active += tracks_.hasInstance(s, t) ? 1 : 0;
            if (s == scene)
            {
                const auto& track = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
                assigned +=
                    track.type == model::TrackType::Plugin && ! track.isFrozen() && ! track.plugin.id.empty() ? 1 : 0;
            }
        }
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
            active += fx_.live(s, e) ? 1 : 0;
    }
    for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
    {
        int slot = 0, track = 0;
        domain::fxSlotOfEngine(e, slot, track);
        const auto& effect = domain::fxSlotOf(project, slot, scene, track);
        assigned += effect.type == model::EffectType::Plugin && ! effect.plugin.id.empty() ? 1 : 0;
    }
    return active + requested + alsoActive > opt_.maxActive || assigned + requested > opt_.maxActive
               ? R::failure("Active plug-in limit reached")
               : R{};
}

plugin::clap::StateStore PluginHost::store() const
{
    std::vector<std::string> below;
    if (const auto b = bundleStore(); ! b.empty())
        below.push_back(b.string()); // a state the session does not have yet (it adopts them at the next frame)
    return plugin::clap::StateStore(opt_.sessionFolder, std::move(below));
}

void PluginHost::adoptSession()
{
    std::set<std::string> named;
    model::forEachPluginState(bus_.project(), [&named](const std::string& id) { named.insert(id); });
    const plugin::clap::StateStore session(opt_.sessionFolder);
    std::error_code ec;
    for (const auto& id : session.ids()) // the project before's (its unsaved states went with it)
        if (! named.contains(id))
            std::filesystem::remove(session.pathOf(id), ec);
    const auto all = store();
    for (const auto& id : named)
    {
        if (std::filesystem::exists(session.pathOf(id), ec))
            continue;
        auto bytes = all.get(id);
        if (! bytes) // nowhere, or damaged: a slot naming it mounts with its defaults either way
        {
            APP_LOG_WARN("plugin", "state %s: %s", id.c_str(), bytes.error().message.c_str());
            continue;
        }
        if (auto put = session.put(bytes.value()); ! put)
            APP_LOG_WARN("plugin", "state %s into the session: %s", id.c_str(), put.error().message.c_str());
    }
}

namespace
{
services::store::Folder collectCompanions(const model::Project& project, const plugin::clap::StateStore& all)
{
    services::store::Folder out {"plugins", {}};
    std::set<std::string> seen;
    model::forEachPluginState(project,
                              [&](const std::string& id)
                              {
                                  if (! seen.insert(id).second)
                                      return;
                                  const auto file = plugin::clap::StateStore::fileNameOf(id);
                                  if (file.empty())
                                      return;
                                  if (auto path = all.locate(id); ! path.empty())
                                      out.files.emplace_back(file, std::move(path));
                                  else
                                      APP_LOG_WARN("plugin", "state %s has no valid copy: not saved (defaults)", id.c_str());
                              });
    return out;
}
} // namespace

services::store::Folder PluginHost::companions(const model::Project& project) const
{
    return collectCompanions(project, store());
}

PluginHost::Companions PluginHost::companionsOnWorker() const
{
    return [session = opt_.sessionFolder](const model::Project& project, const std::filesystem::path& bundle)
    {
        std::vector<std::string> below;
        if (! bundle.empty())
            below.push_back((bundle / "plugins").string());
        return collectCompanions(project, plugin::clap::StateStore(session, std::move(below)));
    };
}

domain::pluginFiles::Sources PluginHost::fileSources(bool all) const
{
    domain::pluginFiles::Sources out {.picked = registry_.files().picked(), .all = all};
    std::string binary;
    if (scanner_ != nullptr)
        domain::pluginFiles::eachPlugin(bus_.project(), [&](const auto& plugin) {
            if (plugin::clap::namesFiles(plugin.id) && ! out.shared.contains(plugin.id) &&
                scanner_->plugin(plugin.id, &binary) != nullptr)
                out.shared.emplace(plugin.id, plugin::clap::sharedFolderOf(binary));
        });
    return out;
}

void PluginHost::attach(Document& document)
{
    document.setBeforeSave([this](const std::filesystem::path& bundle) { return saveFor(bundle); });
    document.setCompanions(companionsOnWorker());
    document.setPluginFiles({.sources = [this](bool all) { return fileSources(all); },
                             .saved = [this](const auto& sources, const auto& collected)
                             {
                                 registry_.files().setBundle(bundle(), true);
                                 registry_.files().saved(sources.picked, collected.done);
                             },
                             .away = [this] { return registry_.files().takeAway(); }});
}

void PluginHost::detach(Document& document)
{
    document.setBeforeSave({});
    document.setCompanions({});
    document.setPluginFiles({});
}

void PluginHost::scanAtBoot()
{
    constexpr int kAtOnce = 4; // the unit's cores; each check loads the program and one plug-in
    const auto one = opt_.scan.atOnce;
    opt_.scan.atOnce = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, kAtOnce);
    // A check inherits the cores of the thread that starts it, and the UI's is tied to one.
    auto scan = base::os::Thread::start({.name = "plug-in scan", .stackBytes = 1024 * 1024}, [this] {
        base::os::widenCurrentAffinity();
        startScan(false);
    });
    if (scan)
        scan.value().join();
    else
        startScan(false);
    opt_.scan.atOnce = one;
}

void PluginHost::startScan(bool background)
{
    if (scanner_ != nullptr || worker_.joinable())
        return;
    APP_LOG_INFO("plugin", "scanning %zu CLAP and %zu LV2 folder(s)", opt_.searchPaths.size(), opt_.lv2Paths.size());
    if (! background)
    {
        scanner_ = runScan(opt_.scan, opt_.searchPaths, opt_.lv2Paths);
        ++scanGeneration_;
        return;
    }
    scanDone_ = false;
    worker_ = std::thread([this, options = opt_.scan, dirs = opt_.searchPaths, lv2Paths = opt_.lv2Paths] {
        auto s = runScan(options, dirs, lv2Paths);
        const std::lock_guard lock(scanMutex_);
        scanned_ = std::move(s);
        scanDone_ = true;
    });
}

void PluginHost::adoptScan()
{
    if (! worker_.joinable() || ! scanDone_)
        return;
    worker_.join();
    const std::lock_guard lock(scanMutex_);
    scanner_ = std::move(scanned_);
    ++scanGeneration_;
}

void PluginHost::rescan()
{
    if (worker_.joinable())
        return; // one is running
    scanner_.reset();
    requestScan();
}

bool PluginHost::loadedFrom(const std::filesystem::path& folder) const
{
    if (scanner_ == nullptr)
        return false;
    const auto mounted = [this](const std::string& id)
    {
        const auto has = [&id](const Mounted& m) { return m.id == id && ! m.failed; };
        return std::ranges::any_of(mounted_, [&](const auto& scene) { return std::ranges::any_of(scene, has); }) ||
               std::ranges::any_of(mountedFx_, [&](const auto& scene) { return std::ranges::any_of(scene, has); });
    };
    return std::ranges::any_of(scanner_->files(), [&](const plugin::scan::ScannedFile& f)
    {
        if (! plugin::scan::containsPath(folder, f.path))
            return false;
        // A CLAP binary stays loaded once it has been used, an LV2 one as long as its plug-in runs.
        return registry_.holds(f.path, true) ||
               std::ranges::any_of(f.plugins, [&](const auto& p)
                                   { return p.info.id.starts_with(plugin::lv2::kIdPrefix) && mounted(p.info.id); });
    });
}

bool PluginHost::readyToMount(const plugin::host::PluginRef& ref, int scene)
{
    if (! loader_)
        return true;
    if (! ref.pluginId.starts_with(plugin::lv2::kIdPrefix) && scanner_ != nullptr)
        if (auto path = plugin::host::resolveBinary(ref, *scanner_); path) // (else the mount reports why)
        {
            using State = plugin::clap::LibraryLoader::State;
            const auto state = loader_->request(path.value(), scene == currentScene_ || scene == queuedScene_);
            if (state != State::Ready && state != State::Failed)
                return false; // being read and opened in the background: the slot waits for it
        }
    // A queued scene can switch at the next boundary. Mount its ready plug-ins in this frame even when the current
    // scene has used its budget.
    if (scene == currentScene_ && scene != queuedScene_)
    {
        if (mountsLeft_ <= 0)
            return false;
        --mountsLeft_;
    }
    return true;
}

bool PluginHost::projectReady() const noexcept
{
    if (project_ != bus_.generation() || ! adopted_ || waitingForMount_ || tracks_.busy() || fx_.busy())
        return false;
    // A stored slot can be retrying its install after a full engine queue.
    for (int scene : {currentScene_, queuedScene_})
    {
        if (scene < 0)
            continue;
        for (int t = 0; t < base::kTracks; ++t)
            if (tracks_.mounted(scene, t) && ! tracks_.live(scene, t) && ! tracks_.failed(scene, t))
                return false;
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
            if (fx_.mounted(scene, e) && ! fx_.live(scene, e) && ! fx_.failed(scene, e))
                return false;
    }
    return true;
}

void PluginHost::reconcile()
{
    waitingForMount_ = false;
    mountsLeft_ =
        opt_.mountsPerFrame > 0 ? opt_.mountsPerFrame : base::kScenes * (base::kTracks + engine::fxbank::kFxSlots);
    const auto& project = bus_.project();
    const auto store = this->store();
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& track = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            const bool wanted =
                track.type == model::TrackType::Plugin && ! track.isFrozen() && ! track.plugin.id.empty();
            auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (! wanted)
            {
                if (! m.id.empty())
                {
                    // TRACK TYPE changed, or the track's own instrument froze (Freeze, an Unfreeze's undo or a
                    // Freeze's redo): it keeps the plug-in, with its state of now. A frozen track pasted over it
                    // with another state does not; one with this same state counts as its own, as a live track
                    // pasted with the same plug-in and state keeps the running instance and its unsaved edits.
                    if (m.id == track.plugin.id && (! track.isFrozen() || m.state == track.plugin.state))
                        keepTrackState(s, t);
                    tracks_.unmount(s, t);
                    m = {};
                }
                if (track.isFrozen() && scanner_ == nullptr)
                    requestScan(); // in the background, for an Unfreeze (its instrument check needs the scan)
                continue;
            }
            const bool same =
                m.id == track.plugin.id && m.state == track.plugin.state && (! m.failed || m.scan == scanGeneration_);
            if (same && ! m.failed && m.preset != track.plugin.preset && ! track.plugin.state.empty())
            {
                tracks_.setPresetRef(s, t, track.plugin.preset); // the preset reference alone: the state is the sound
                m.preset = track.plugin.preset;
            }
            if (same && (m.failed || m.preset == track.plugin.preset)) // (else: no state, so its preset is the sound)
            {
                if (! m.failed && m.bypass != track.plugin.bypass) // BYPASS alone: the live plug-in stays
                {
                    tracks_.setBypass(s, t, track.plugin.bypass);
                    m.bypass = track.plugin.bypass;
                }
                continue;
            }
            if (scanner_ == nullptr)
                requestScan(); // in the background: the slot waits for it
            if (scanner_ == nullptr)
            {
                waitingForMount_ = true;
                continue;
            }
            plugin::host::PluginRef ref;
            ref.pluginId = track.plugin.id;
            ref.stateFile = track.plugin.state;
            ref.presetRef = track.plugin.preset;
            ref.bypass = track.plugin.bypass;
            if (! readyToMount(ref, s))
            {
                waitingForMount_ = true;
                continue; // paced loading: a later frame
            }
            const auto* held = heldFor(track.plugin.state, store);
            auto r = tracks_.mount(s, t, ref, *scanner_, store, held);
            m = {track.plugin.id, track.plugin.state, ! r, scanGeneration_, track.plugin.bypass, track.plugin.preset};
            if (! r)
            {
                tracks_.unmount(s, t);
                lastError_ = r.error().message;
                APP_LOG_WARN("plugin", "scene %d track %d: %s: %s", s + 1, t + 1, track.plugin.id.c_str(),
                             lastError_.c_str());
            }
            else if (! tracks_.lastError().empty() && ! track.plugin.state.empty())
                APP_LOG_WARN("plugin", "scene %d track %d: state %s: %s", s + 1, t + 1, track.plugin.state.c_str(),
                             tracks_.lastError().c_str());
        }
    reconcileFx(store);
}

void PluginHost::exchange(int scene, int a, int b)
{
    if (scene < 0 || scene >= base::kScenes || a < 0 || a >= base::kTracks || b < 0 || b >= base::kTracks || a == b)
        return;
    auto& row = mounted_[static_cast<std::size_t>(scene)];
    std::swap(row[static_cast<std::size_t>(a)], row[static_cast<std::size_t>(b)]);
    tracks_.exchange(scene, a, b);
    auto& fxRow = mountedFx_[static_cast<std::size_t>(scene)];
    for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
        std::swap(fxRow[static_cast<std::size_t>(engine::fxbank::insertSlot(a, u))],
                  fxRow[static_cast<std::size_t>(engine::fxbank::insertSlot(b, u))]);
    fx_.exchange(scene, a, b);
}

plugin::clap::Instance* PluginHost::liveInsert(int scene, int track, int insert) noexcept
{
    if (insert < 0)
        return tracks_.live(scene, track) ? &tracks_.node(scene, track)->instance() : nullptr;
    const int slot = engine::fxbank::insertSlot(track, insert);
    return fx_.live(scene, slot) ? &fx_.node(scene, slot)->instance() : nullptr;
}

void PluginHost::clearParams(int scene)
{
    if (scene < 0 || scene >= base::kScenes)
        return;
    const auto take = [&](plugin::clap::Instance* inst, const domain::plugins::PluginPlace& place) {
        if (inst == nullptr)
            return;
        for (const auto& c : inst->takeParamClears())
            if (auto change = domain::plugins::clearParamReferences(
                    bus_.project(), place, inst->info().id, c.id,
                    {(c.flags & CLAP_PARAM_CLEAR_AUTOMATIONS) != 0, (c.flags & CLAP_PARAM_CLEAR_MODULATIONS) != 0,
                     (c.flags & CLAP_PARAM_CLEAR_ALL) != 0}))
                bus_.execute(std::move(change));
    };
    for (int t = 0; t < base::kTracks; ++t)
        for (int insert = -1; insert < base::kInsertsPerTrack; ++insert)
            take(liveInsert(scene, t, insert),
                 {scene, t, insert < 0 ? std::nullopt : std::optional(base::insertFxSlot(insert))});
    for (int slot = engine::fxbank::kSendSlot; slot < engine::fxbank::kFxSlots; ++slot)
        if (fx_.live(scene, slot))
            take(&fx_.node(scene, slot)->instance(), {scene, 0, engine::fxbank::busAddress(slot)});
}

void PluginHost::trackPluginChosen(int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return;
    auto& pads = instruments_[scene * base::kTracks + track];
    pads = {};
    pads.plugin = bus_.project().scenes[scene].tracks[track].plugin.id;
    pads.announce = pads.wantsPads = true;
}

const model::MidiScale* PluginHost::padMap(int scene, int track) const
{
    const auto at = instruments_.find(scene * base::kTracks + track);
    if (at == instruments_.end() || at->second.map == model::MidiScale {} ||
        at->second.plugin != bus_.project().scenes[scene].tracks[track].plugin.id)
        return nullptr;
    return &at->second.map;
}

void PluginHost::readInstruments(int scene)
{
    if (scene < 0 || scene >= base::kScenes)
        return;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = bus_.project().scenes[scene].tracks[t];
        const auto* inst = liveInsert(scene, t, -1);
        if (inst == nullptr || track.type != model::TrackType::Plugin || inst->info().id != track.plugin.id ||
            model::drums::isFoundry(track)) // (Foundry's pads come with the choice: domain::plugins::setTrackPlugin)
            continue;
        auto& pads = instruments_[scene * base::kTracks + t];
        if (pads.plugin != track.plugin.id)
        {
            pads = {};
            pads.plugin = track.plugin.id;
        }
        if (std::exchange(pads.announce, false) && notice_ && inst->ports().mainIn >= 0)
            notice_(std::string(gui::pluginName(track.plugin.id, track.plugin.name)) + " HEARS LINE IN");
        if (pads.read == inst && pads.serial == inst->noteNamesSerial())
            continue;
        const bool sameOne = pads.read == inst;
        pads.read = inst;
        pads.serial = inst->noteNamesSerial();
        std::vector<model::drums::NamedKey> keys;
        for (const auto& n : inst->noteNames())
            keys.push_back({n.key, n.name});
        auto map = model::drums::namedPadMap(track.plugin.name, keys);
        const auto was = std::exchange(pads.map, map);
        const bool followed = domain::plugins::followPadMap(bus_, scene, t, was, map);
        if (keys.empty())
        {
            if (was != model::MidiScale {})
                pads.leftAlone = ! followed;
        }
        else if (std::exchange(pads.wantsPads, false))
            domain::plugins::givePadMap(bus_, scene, t, map);
        else if (was == model::MidiScale {} && sameOne && ! pads.leftAlone && inst->steps().source() != nullptr)
            domain::plugins::turnPadMapOn(bus_, scene, t, map); // switched on by hand: its page is open
    }
}

void PluginHost::takeMotion(int scene, const Moved& moved)
{
    const auto take = [&](int s) {
        if (s < 0 || s >= base::kScenes)
            return;
        for (int t = 0; t < base::kTracks; ++t)
            for (int insert = -1; insert < base::kInsertsPerTrack; ++insert)
            {
                auto* inst = liveInsert(s, t, insert);
                if (inst == nullptr)
                    continue;
                inst->takeMoved(moved_);
                if (s != scene)
                    continue;
                for (const auto& m : moved_)
                {
                    const auto* p = inst->param(m.id);
                    auto key = track::motionKey(*inst, insert, m.id);
                    if (p == nullptr || key.empty())
                        continue;
                    moved(t, std::make_shared<const model::pluginmotion::Target>(model::pluginmotion::Target {
                                 std::move(key), inst->info().name, p->name, p->minValue, p->maxValue, p->stepped()}),
                          m.value);
                }
            }
    };
    take(currentScene_);
    if (queuedScene_ != currentScene_)
        take(queuedScene_);
}

void PluginHost::setMotionRest(int scene, int track, std::string_view key, plugin::clap::Instance::MotionRest why,
                               bool on)
{
    const auto lane = model::pluginmotion::parse(key);
    if (! lane || scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return;
    // Not only a live one: a rest also ends in an instance that rings out after its scene, which may come back.
    plugin::clap::Instance* inst = nullptr;
    if (lane->insert < 0)
        inst = tracks_.hasInstance(scene, track) ? &tracks_.node(scene, track)->instance() : nullptr;
    else if (auto* node = fx_.node(scene, engine::fxbank::insertSlot(track, lane->insert)))
        inst = &node->instance();
    if (inst != nullptr && inst->info().id == lane->plugin)
        inst->setMotionRest(track::parameterId(*inst, lane->parameter), why, on);
}

bool PluginHost::keepsNote(int scene, int track, int played, int held)
{
    return tracks_.live(scene, track) && tracks_.node(scene, track)->instance().steps().keeps(played, held);
}

void PluginHost::reconcileFx(const plugin::clap::StateStore& store)
{
    const auto& project = bus_.project();
    for (int s = 0; s < base::kScenes; ++s)
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            int slot = 0, track = 0;
            domain::fxSlotOfEngine(e, slot, track);
            const auto& fx = domain::fxSlotOf(project, slot, s, track);
            const bool wanted = fx.type == model::EffectType::Plugin && ! fx.plugin.id.empty();
            auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)];
            if (! wanted)
            {
                if (! m.id.empty())
                {
                    if (m.id == fx.plugin.id) // the slot changed type: it keeps the plug-in, with its state of now
                        keepFxState(s, e, slot, track);
                    fx_.unmount(s, e);
                    m = {};
                }
                continue;
            }
            const bool same =
                m.id == fx.plugin.id && m.state == fx.plugin.state && (! m.failed || m.scan == scanGeneration_);
            if (same && ! m.failed && m.preset != fx.plugin.preset && ! fx.plugin.state.empty())
            {
                fx_.setPresetRef(s, e, fx.plugin.preset); // the preset reference alone: the state is the sound
                m.preset = fx.plugin.preset;
            }
            if (same && (m.failed || m.preset == fx.plugin.preset)) // (else: no state, so its preset is the sound)
                continue;
            if (scanner_ == nullptr)
                requestScan(); // in the background: the slot waits for it
            if (scanner_ == nullptr)
            {
                waitingForMount_ = true;
                continue;
            }
            plugin::host::PluginRef ref;
            ref.pluginId = fx.plugin.id;
            ref.pathHint = fx.plugin.path;
            ref.stateFile = fx.plugin.state;
            ref.presetRef = fx.plugin.preset;
            if (! readyToMount(ref, s))
            {
                waitingForMount_ = true;
                continue; // paced loading: a later frame
            }
            auto r = fx_.mount(s, e, ref, *scanner_, store, heldFor(fx.plugin.state, store));
            // An FX slot's BYPASS is the slot's own (the engine's), not the mount's.
            m = {fx.plugin.id, fx.plugin.state, ! r, scanGeneration_, false, fx.plugin.preset};
            if (! r)
            {
                fx_.unmount(s, e);
                lastError_ = r.error().message;
                APP_LOG_WARN("plugin", "scene %d FX slot %d: %s: %s", s + 1, e, fx.plugin.id.c_str(),
                             lastError_.c_str());
            }
        }
}

void PluginHost::keepFxState(int scene, int engineSlot, int slot, int track)
{
    if (! fx_.live(scene, engineSlot))
        return; // stored state is what the project already names
    // With the edits still queued (the slot may run it no more).
    auto st = fx_.state(scene, engineSlot);
    if (! st || st.value().empty())
        return;
    if (const auto id = keep(st.value()); ! id.empty()) // into the store, else held until the first save
        domain::recordFxPluginState(bus_, slot, scene, track, id);
}

bool PluginHost::Mounted::matchesFx(const model::EffectSlot& fx) const
{
    return ! failed && ! id.empty() && fx.type == model::EffectType::Plugin && fx.plugin.id == id &&
           fx.plugin.state == state && (! state.empty() || fx.plugin.preset == preset);
}

bool PluginHost::currentFx(int scene, int slot, int track) const
{
    if (project_ != bus_.generation() || scene < 0 || scene >= base::kScenes || ! base::validFxSlot(slot))
        return false;
    const int e = domain::fxEngineSlot(slot, track);
    if (! fx_.live(scene, e))
        return false;
    const auto& m = mountedFx_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(e)];
    return m.matchesFx(domain::fxSlotOf(bus_.project(), slot, scene, track));
}

bool PluginHost::fxPresetSlotOpen(int scene, int slot, int track)
{
    if (project_ != bus_.generation() || scene < 0 || scene >= base::kScenes || ! base::validFxSlot(slot))
        return false;
    const int e = domain::fxEngineSlot(slot, track);
    if (fx_.node(scene, e) == nullptr)
        return false;
    const auto& m = mountedFx_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(e)];
    return m.matchesFx(domain::fxSlotOf(bus_.project(), slot, scene, track));
}

void PluginHost::keepFxState(int scene, int slot, int track)
{
    if (currentFx(scene, slot, track))
        keepFxState(scene, domain::fxEngineSlot(slot, track), slot, track);
}

base::Result<void> PluginHost::canThaw(int scene, int track, int requested, const model::PluginInstrument* incoming,
                                       bool history, int alsoActive)
{
    const auto& old = bus_.project().scenes[scene].tracks[track];
    if (! history)
        if (auto r = checkSelection(scene, false, requested, alsoActive); ! r)
            return r;
    if (! scanner_)
        requestScan();
    if (! scanner_)
        return base::Result<void>::failure("Scanning instruments; try again");
    const auto& p = incoming ? *incoming : old.plugin;
    plugin::host::PluginRef ref;
    ref.pluginId = p.id;
    auto path = plugin::host::resolveBinary(ref, *scanner_);
    if (! path)
        return path.error();
    auto made = plugin::clap::Instance::create(registry_, path.value(), p.id, plugin::clap::Role::Instrument);
    if (! made)
        return made.error();
    // As a mount (PluginTracks::mount, bringUp): a state or preset that is missing or refused leaves the instrument at
    // its defaults, said once, rather than keeping the track frozen for good.
    if (! p.state.empty())
    {
        const auto held = held_.find(p.state);
        const auto state = held != held_.end() ? base::Result<std::vector<std::byte>>(held->second)
                                               : store().get(p.state);
        if (! state || ! made.value()->loadState(state.value()))
            thawWarning_ = "Instrument state not restored: defaults";
    }
    else if (! p.preset.empty())
    {
        std::uint32_t kind = 0;
        std::string location, key;
        if (plugin::clap::parsePresetRef(p.preset, kind, location, key))
            if (! made.value()->loadPreset(kind, location, key))
                thawWarning_ = "Instrument preset not loaded: defaults";
    }
    return made.value()->activate(base::kEngineRate);
}

base::Result<std::string> PluginHost::freezeState(int scene, int track, domain::render::Plugins* print)
{
    const auto& target = bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    auto& mounted = mounted_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    if (sameProject() && ! mounted.id.empty() && mounted.id == target.plugin.id &&
        (mounted.failed || tracks_.failed(scene, track)))
        return base::Result<std::string>::failure("The instrument could not be loaded"); // (no load to wait for)
    // Not only a live slot: one whose scene left the window keeps the state it went down with (PluginTracks::state).
    if (! sameProject() || ! tracks_.mounted(scene, track) || mounted.id != target.plugin.id ||
        mounted.state != target.plugin.state || mounted.preset != target.plugin.preset)
        return base::Result<std::string>::failure("Wait for the instrument to load");
    auto state = tracks_.state(scene, track);
    if (! state)
        return state.error();
    const auto id = keep(state.value());
    if (id != target.plugin.state)
    {
        domain::plugins::recordPluginState(bus_, scene, track, id);
        if (target.plugin.state != id)
            return base::Result<std::string>::failure("Could not save the instrument state");
        mounted.state = id;
    }
    if (print)
    {
        const auto ref = tracks_.ref(scene, track);
        if (! ref)
            return base::Result<std::string>::failure("The instrument is unavailable");
        print->registry = &registry_;
        print->binary = [path = ref->pathHint](const auto&) -> base::Result<std::string> { return path; };
        print->state = [bytes = std::move(state.value())](const auto&) -> base::Result<std::vector<std::byte>>
        { return bytes; };
    }
    return id;
}

void PluginHost::keepTrackState(int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || ! tracks_.live(scene, track))
        return; // stored state is what the project already names
    const auto& m = mounted_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    const auto& plugin =
        bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (m.id.empty() || m.failed || plugin.id != m.id)
        return;
    auto st = tracks_.state(scene, track); // with the edits still queued
    if (! st || st.value().empty())
        return;
    if (const auto id = keep(st.value()); ! id.empty()) // into the store, else held until the first save
        domain::plugins::recordPluginState(bus_, scene, track, id);
}

const std::vector<std::byte>* PluginHost::heldFor(const std::string& stateId, const plugin::clap::StateStore& store)
{
    const auto h = held_.find(stateId);
    if (h == held_.end())
        return nullptr;
    if (store.put(h->second))
    {
        held_.erase(h); // the store takes it now
        return nullptr;
    }
    return &h->second;
}

void PluginHost::recordFxStates(plugin::host::StatePlace place)
{
    for (int s = 0; s < base::kScenes; ++s)
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)];
            if (m.id.empty() || m.failed || ! place.includes(s, engine::fxbank::trackOf(e)))
                continue;
            const auto ref = fx_.ref(s, e);
            if (! ref || ref->stateFile.empty() || ref->stateFile == m.state)
                continue;
            int slot = 0, track = 0;
            domain::fxSlotOfEngine(e, slot, track);
            // Undo can select another sound of this same plug-in before the host's next frame.
            if (! m.matchesFx(domain::fxSlotOf(bus_.project(), slot, s, track)))
                continue;
            m.state = ref->stateFile; // before the project changes: not a reason to mount again
            domain::recordFxPluginState(bus_, slot, s, track, ref->stateFile);
        }
}

int PluginHost::save(bool settle)
{
    const auto written = saveInto(settle);
    return written ? written.value() : 0; // (logged; the next autosave tries again)
}

base::Result<int> PluginHost::saveInto(bool settle, plugin::host::StatePlace place)
{
    if (! sameProject())
        return 0; // OPEN / CREATE NEW since the last frame: the slots hold the project before's states, not this one's
    const auto store = this->store();
    std::optional<base::Error> failed;              // the first state that could not be written
    for (auto h = held_.begin(); place.scene < 0 && h != held_.end();) // the states the store could not take when they were named
    {
        auto put = store.put(h->second);
        if (! put && ! failed)
            failed = put.error();
        h = put ? held_.erase(h) : std::next(h);
    }
    auto written = tracks_.saveDirty(store, settle, place);
    if (! written)
    {
        lastError_ = written.error().message;
        APP_LOG_WARN("plugin", "saving states: %s", lastError_.c_str());
        failed = failed ? failed : written.error();
    }
    auto writtenFx = fx_.saveDirty(store, settle, place);
    if (! writtenFx)
    {
        lastError_ = writtenFx.error().message;
        APP_LOG_WARN("plugin", "saving FX states: %s", lastError_.c_str());
        failed = failed ? failed : writtenFx.error();
    }
    recordFxStates(place);
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (m.id.empty() || m.failed || ! place.includes(s, t))
                continue;
            const auto ref = tracks_.ref(s, t);
            if (! ref || ref->stateFile.empty() || ref->stateFile == m.state)
                continue;
            const auto& track = bus_.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            // The project changed since the last frame (a save right after CREATE NEW / OPEN): not this slot's now.
            if (track.type != model::TrackType::Plugin || track.isFrozen() || track.plugin.id != m.id ||
                track.plugin.state != m.state)
                continue;
            m.state = ref->stateFile; // before the project changes: not a reason to mount again
            domain::plugins::recordPluginState(bus_, s, t, ref->stateFile);
        }
    if (registry_.files().pickedOne())
        bus_.markModified({}); // the states can be the same as before
    if (failed) // (the ones written are recorded)
        return *failed;
    return (written ? written.value() : 0) + (writtenFx ? writtenFx.value() : 0);
}

base::Result<void> PluginHost::saveFor(const std::filesystem::path& bundle)
{
    (void) bundle; // the save takes the states the project names from the session (companions())
    if (auto written = saveInto(true); ! written)
        return written.error();
    return {};
}

// ---- PRESETS ----
class PluginHost::TrackSlot final : public PresetSlot
{
public:
    TrackSlot(PluginHost& host, int scene, int track) : host_(host), scene_(scene), track_(track) {}
    plugin::clap::Instance* instance() override
    {
        // The instance while the slot is live, and the one still coming down right after a preset load (a preset
        // browser re-lists and reloads the slot at once): hasInstance covers both.
        auto& t = host_.tracks_;
        auto* node = t.hasInstance(scene_, track_) ? t.node(scene_, track_) : nullptr;
        return node != nullptr ? &node->instance() : nullptr;
    }
    base::Result<std::vector<std::byte>> captureState() override
    {
        auto& t = host_.tracks_;
        if (! t.hasInstance(scene_, track_))
            return base::Result<std::vector<std::byte>>::failure("No plug-in is loaded");
        return t.state(scene_, track_); // the slot keeps what it took, so the next save does not record the state before
    }
    std::string presetRef() const override
    {
        return host_.bus_.project()
            .scenes[static_cast<std::size_t>(scene_)]
            .tracks[static_cast<std::size_t>(track_)]
            .plugin.preset;
    }
    const model::PluginInstrument& model() const
    {
        return host_.bus_.project()
            .scenes[static_cast<std::size_t>(scene_)]
            .tracks[static_cast<std::size_t>(track_)]
            .plugin;
    }
    model::PresetMark mark() const override { return model().mark; }
    std::string stateId() const override { return model().state; }
    std::string pluginName() const override { return model().name; }
    base::Result<void> commit(std::vector<std::byte> before, std::unique_ptr<plugin::clap::Instance> fresh,
                              std::vector<std::byte> after, std::string ref, std::string_view label,
                              model::PresetMark mark) override
    {
        return host_.commitPreset(scene_, track_, std::move(before), std::move(fresh), std::move(after), std::move(ref),
                                  label, std::move(mark));
    }
    base::Result<void> saved(std::vector<std::byte> state, model::PresetMark mark, std::string_view label) override
    {
        mark.snapshot = host_.keep(state);
        if (! mark.snapshot.empty())
        {
            domain::plugins::recordPluginState(host_.bus_, scene_, track_, mark.snapshot);
            auto& m = host_.mounted_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(track_)];
            m.state = mark.snapshot; // the slot holds it: the record does not mount it again
        }
        domain::plugins::setTrackPresetMark(host_.bus_, scene_, track_, mark, label);
        return {};
    }
    void rename(model::PresetMark mark, std::string_view label) override
    {
        domain::plugins::setTrackPresetMark(host_.bus_, scene_, track_, mark, label);
    }

private:
    PluginHost& host_;
    int scene_, track_;
};

// An FX slot's plug-in (scene, engine slot e; the model's FxSlot `slot` of `track`).
class PluginHost::FxSlot final : public PresetSlot
{
public:
    FxSlot(PluginHost& host, int scene, int engineSlot)
        : host_(host), scene_(scene), e_(engineSlot), project_(host.bus_.generation()),
          mount_(host.fx_.generation(scene, engineSlot))
    {
        domain::fxSlotOfEngine(e_, slot_, track_);
    }
    plugin::clap::Instance* instance() override
    {
        if (project_ != host_.bus_.generation() || mount_ != host_.fx_.generation(scene_, e_) ||
            ! host_.fxPresetSlotOpen(scene_, slot_, track_))
            return nullptr;
        auto* node = host_.fx_.node(scene_, e_);
        return node != nullptr ? &node->instance() : nullptr;
    }
    base::Result<std::vector<std::byte>> captureState() override
    {
        if (! instance())
            return base::Result<std::vector<std::byte>>::failure("No plug-in is loaded");
        return host_.fx_.state(scene_, e_);
    }
    std::string presetRef() const override
    {
        return domain::fxSlotOf(host_.bus_.project(), slot_, scene_, track_).plugin.preset;
    }
    const model::PluginFx& model() const
    {
        return domain::fxSlotOf(host_.bus_.project(), slot_, scene_, track_).plugin;
    }
    model::PresetMark mark() const override { return model().mark; }
    std::string stateId() const override { return model().state; }
    std::string pluginName() const override { return model().name; }
    std::string chip() const override { return slot_ == 2 ? "SEND" : slot_ == 3 ? "MST" : std::string(); }
    base::Result<void> commit(std::vector<std::byte> before, std::unique_ptr<plugin::clap::Instance> fresh,
                              std::vector<std::byte> after, std::string ref, std::string_view label,
                              model::PresetMark mark) override
    {
        return host_.commitFxPreset(scene_, e_, std::move(before), std::move(fresh), std::move(after), std::move(ref),
                                    label, std::move(mark));
    }
    base::Result<void> saved(std::vector<std::byte> state, model::PresetMark mark, std::string_view label) override
    {
        mark.snapshot = host_.keep(state);
        if (! mark.snapshot.empty())
        {
            domain::recordFxPluginState(host_.bus_, slot_, scene_, track_, mark.snapshot);
            auto& m = host_.mountedFx_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(e_)];
            m.state = mark.snapshot;
        }
        domain::setFxPluginMark(host_.bus_, slot_, scene_, track_, mark, label);
        return {};
    }
    void rename(model::PresetMark mark, std::string_view label) override
    {
        domain::setFxPluginMark(host_.bus_, slot_, scene_, track_, mark, label);
    }

private:
    PluginHost& host_;
    int scene_, e_, slot_ = 0, track_ = 0;
    const std::uint64_t project_, mount_;
};

std::unique_ptr<PresetSlot> PluginHost::presetFxSlot(int scene, int slot, int track)
{
    if (! fxPresetSlotOpen(scene, slot, track))
        return nullptr;
    return std::make_unique<FxSlot>(*this, scene, domain::fxEngineSlot(slot, track));
}

base::Result<void> PluginHost::commitFxPreset(int scene, int engineSlot, std::vector<std::byte> before,
                                              std::unique_ptr<plugin::clap::Instance> fresh,
                                              std::vector<std::byte> after, std::string ref, std::string_view label,
                                              model::PresetMark mark)
{
    using R = base::Result<void>;
    auto& m = mountedFx_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(engineSlot)];
    int slot = 0, track = 0;
    domain::fxSlotOfEngine(engineSlot, slot, track);
    const auto& fx = domain::fxSlotOf(bus_.project(), slot, scene, track);
    if (m.id.empty() || m.failed || fx.type != model::EffectType::Plugin || fx.plugin.id != m.id ||
        fx_.node(scene, engineSlot) == nullptr || fresh == nullptr || fresh->info().id != m.id)
        return R::failure("The plug-in changed");
    const std::string beforeId = keep(before), afterId = keep(after);
    // The state from before, recorded first (no undo step): the preset's undo step brings it back.
    if (! beforeId.empty())
        domain::recordFxPluginState(bus_, slot, scene, track, beforeId);
    const std::string stored = ! afterId.empty() && held_.count(afterId) == 0 ? afterId : std::string{};
    if (auto r = fx_.replace(scene, engineSlot, std::move(fresh), std::move(after), stored, ref); ! r)
        return r;
    m.state = afterId; // the slot holds it now: the change below does not mount it again
    m.preset = ref;
    mark.snapshot = afterId;
    domain::setFxPluginState(bus_, slot, scene, track, afterId, ref, label, &mark);
    return {};
}

std::unique_ptr<PresetSlot> PluginHost::presetSlot(int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || ! tracks_.hasInstance(scene, track))
        return nullptr;
    return std::make_unique<TrackSlot>(*this, scene, track);
}

std::string PluginHost::keep(const std::vector<std::byte>& state)
{
    if (state.empty())
        return {};
    const std::string id = base::Sha256::contentId(state);
    auto put = store().put(state);
    if (put)
        return id;
    APP_LOG_WARN("plugin", "preset state: %s (kept in memory)", put.error().message.c_str());
    held_.emplace(id, state);
    return id;
}

base::Result<void> PluginHost::commitPreset(int scene, int track, std::vector<std::byte> before,
                                            std::unique_ptr<plugin::clap::Instance> fresh, std::vector<std::byte> after,
                                            std::string ref, std::string_view label, model::PresetMark mark)
{
    using R = base::Result<void>;
    auto& m = mounted_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    const auto& plugin =
        bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (m.id.empty() || m.failed || plugin.id != m.id || ! tracks_.hasInstance(scene, track) || fresh == nullptr ||
        fresh->info().id != m.id)
        return R::failure("The plug-in changed");
    const std::string beforeId = keep(before), afterId = keep(after);
    // The state from before, recorded first (no undo step): the preset's undo step brings it back.
    if (! beforeId.empty())
        domain::plugins::recordPluginState(bus_, scene, track, beforeId);
    const std::string stored = ! afterId.empty() && held_.count(afterId) == 0 ? afterId : std::string{};
    if (auto r = tracks_.replace(scene, track, std::move(fresh), std::move(after), stored, ref); ! r)
        return r;
    m.state = afterId; // the slot holds it now: the change below does not mount it again
    m.preset = ref;
    mark.snapshot = afterId;
    domain::plugins::setTrackPreset(bus_, scene, track, afterId, ref, label, &mark);
    return {};
}

domain::render::Plugins PluginHost::forRender(model::Project& copy)
{
    auto bytes = std::make_shared<std::map<std::string, std::vector<std::byte>>>();
    struct Running
    {
        std::string id, hint, path; // a mounted slot: plug-in id, the project's path hint, the binary it runs
    };
    std::vector<Running> running;
    // The slot's state now into the copy (by its content id), its bytes into memory; a slot on its defaults, or whose
    // plug-in could not save, keeps the project's id.
    const auto take = [&](std::string& stateId, base::Result<std::vector<std::byte>> now)
    {
        if (! now || now.value().empty())
            return;
        stateId = base::Sha256::contentId(now.value());
        bytes->insert_or_assign(stateId, std::move(now.value()));
    };
    // Only a slot mounted from what the project names (a project changed since the last frame keeps its own, and one
    // replaced since then has none mounted yet).
    const bool same = sameProject();
    const auto current = [same](const Mounted& m, const std::string& id, const std::string& state)
    { return same && ! m.failed && ! id.empty() && m.id == id && m.state == state; };
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& track = copy.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            const auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            if (track.type != model::TrackType::Plugin || ! current(m, track.plugin.id, track.plugin.state))
                continue;
            take(track.plugin.state, tracks_.stateNow(s, t));
            if (const auto ref = tracks_.ref(s, t))
                running.push_back({ref->pluginId, {}, ref->pathHint});
        }
    for (int s = 0; s < base::kScenes; ++s)
        for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
        {
            int slot = 0, track = 0;
            domain::fxSlotOfEngine(e, slot, track);
            auto& fx = const_cast<model::EffectSlot&>(domain::fxSlotOf(copy, slot, s, track)); // the caller's copy
            const auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)];
            if (! same || ! m.matchesFx(fx))
                continue;
            take(fx.plugin.state, fx_.stateNow(s, e));
            if (const auto ref = fx_.ref(s, e))
                running.push_back({ref->pluginId, fx.plugin.path, ref->pathHint});
        }

    // The states held in memory (a project without a bundle yet, a store that could not take them): a slot naming one
    // that is not mounted from it yet (an undo since the last frame) renders it too, as live it would.
    if (same)
        for (const auto& [id, held] : held_)
            bytes->emplace(id, held);

    domain::render::Plugins out;
    out.registry = &registry_;
    out.binary = [running = std::move(running),
                  scanner = scanner_.get()](const plugin::host::PluginRef& ref) -> base::Result<std::string>
    {
        // What the live slot runs (a newer scan does not mount it again), the same hint first.
        const Running* any = nullptr;
        for (const auto& r : running)
            if (r.id == ref.pluginId)
            {
                if (r.hint == ref.pathHint)
                    return r.path;
                any = any != nullptr ? any : &r;
            }
        if (scanner != nullptr)
            return plugin::host::resolveBinary(ref, *scanner);
        if (any != nullptr)
            return any->path;
        return base::Result<std::string>::failure("The plug-ins are not scanned yet", ref.pluginId);
    };
    out.state = [bytes, store = store()](const std::string& id) -> base::Result<std::vector<std::byte>>
    {
        if (const auto it = bytes->find(id); it != bytes->end())
            return it->second;
        return store.get(id);
    };
    return out;
}

void PluginHost::followBundle(bool same)
{
    const bool back = registry_.files().cameBack();
    auto now = bundle();
    const bool elsewhere = ! same || now.native() != filesIn_.native();
    if (! elsewhere && ! back)
        return;
    const auto before = std::exchange(filesIn_, std::move(now));
    if (elsewhere)
        registry_.files().setBundle(filesIn_, same);
    std::error_code ec;
    const bool renamed = elsewhere && ! before.empty() && ! std::filesystem::exists(before, ec);
    if (! same || (! renamed && ! back))
        return;
    const auto hasOthers = [&](const plugin::clap::Instance& instance)
    { return (renamed && instance.hasFilesIn(before)) || (back && instance.missedCopies()); };
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            const auto* node = m.id.empty() ? nullptr : tracks_.node(s, t);
            if (node == nullptr || ! hasOthers(node->instance()) || ! saveInto(true, {s, t}))
                continue;
            tracks_.unmount(s, t);
            m = {};
            reconcileGate_.again();
        }
}

void PluginHost::frame(std::uint32_t nowMs, int currentScene, int queuedScene)
{
    const bool same = sameProject();
    followBundle(same);
    if (! same)
    {
        // OPEN / CREATE NEW: every slot comes down without its state (the project before's, edits it had included),
        // even one that names the same plug-in and state; reconcile() mounts the new project's afresh.
        for (int s = 0; s < base::kScenes; ++s)
        {
            for (int t = 0; t < base::kTracks; ++t)
                if (auto& m = mounted_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]; ! m.id.empty())
                {
                    tracks_.unmount(s, t);
                    m = {};
                }
            for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
                if (auto& m = mountedFx_[static_cast<std::size_t>(s)][static_cast<std::size_t>(e)]; ! m.id.empty())
                {
                    fx_.unmount(s, e);
                    m = {};
                }
        }
        instruments_.clear();
        project_ = bus_.generation();
        adopted_ = false;
    }
    if (! adopted_) // the first frame, and after OPEN / CREATE NEW
    {
        adoptSession();
        adopted_ = true;
    }
    adoptScan();
    currentScene_ = currentScene;
    queuedScene_ = queuedScene;
    tracks_.setScenes(currentScene, queuedScene);
    fx_.setScenes(currentScene, queuedScene);
    if (reconcileGate_.due({bus_.changes(), scanGeneration_, scanner_ != nullptr ? 1u : 0u,
                            static_cast<std::uint64_t>(currentScene), static_cast<std::uint64_t>(queuedScene)}))
    {
        reconcile();
        if (waitingForMount_)
            reconcileGate_.again();
    }
    fx_.idle(nowMs);
    tracks_.idle(nowMs); // and the bridge's collect
    clearParams(currentScene);
    readInstruments(currentScene);
    if (queuedScene != currentScene)
    {
        clearParams(queuedScene);
        readInstruments(queuedScene);
    }
    if (nowMs - savedMs_ >= opt_.autosaveMs)
    {
        savedMs_ = nowMs;
        save();
    }
}
} // namespace app
