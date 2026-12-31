// The PLUGIN tracks of the open project in the engine (plan §10.2): plugin::host::PluginTracks driven by the project.
// Every frame the wanted slots are read from the project (a PLUGIN track with a plug-in id: the id and the state's
// content id, Track::plugin) and only the differences are mounted / unmounted, so a project open, undo and the
// TRACK screens take the same path. The engine's current and queued scene (UiFeed) move PluginTracks' live window.
//
// The scanner (plugin/scan) lists CLAP and LV2 plug-ins once, at boot on the unit or in the background on first
// use on the desktop. Pickers and slots share the list, even when it is empty. A plug-in that is not
// installed stays unmounted until the next scan (rescan()). A track's BYPASS (Track::plugin.bypass) reaches its plug-in
// without mounting it again.
//
// STATES (clap::StateStore, content-addressed) are written into the SESSION store (Options::sessionFolder, the app's
// <data>/System/plugin-session), never into the project's bundle: autosave writes the changed ones every few seconds
// and records their ids in the project (domain/PluginState, no undo step), preset loads put theirs there. When a
// project comes in (the first frame, OPEN, CREATE NEW), the session adopts it: it keeps exactly the states that project
// names, copied from the bundle's plugins/ when only there, and drops the rest. From then on everything the session
// can bring back (undo, redo, an autosave copy after a crash) is in the session store, whatever happens to the bundle
// (SAVE AS, a rename, SAVE TO USB); reads fall back to the bundle's store for a state not adopted yet.
// A user SAVE (attach(): the Document's hooks) writes the changed states first (saveFor), with the knob turns still
// queued for the audio thread in them (Instance::saveSettledState), and the save then rebuilds the bundle's plugins/
// from exactly the states the saved project names (companions()), and the states a session goes through while a
// plug-in is edited stay out of it. The one exception: while the save carries a scene chunk the project was not read
// from whole, the bundle also keeps the states it held when it was opened, which that chunk may name (services/store
// SaveOptions::unreadScenes). A project replaced (OPEN, CREATE NEW) before the next frame:
// a save writes none of its states, and the next frame mounts every slot of the new one afresh.
//
// PRESETS (app/PluginPresets over presetSlot()): a preset loaded on a track replaces its instance with the fresh one
// it was tried on and makes the project name the new state and preset (Track::plugin.preset) as one undo step, the
// state from before recorded first; undo or redo mounts the slot again from the state it names. States a preset load
// names while the project has no bundle (or its store cannot take them) are held in memory, mounted from there, and
// put into the store of the next save.
//
// PLUGIN FX slots (FX1 / FX2 of every track, SEND, MASTER whose effect is PLUGIN with a plug-in: EffectSlot::plugin)
// take the same path through plugin::host::PluginFxSlots (fx()): reconciled from the project every frame, the same
// window, the same store, the same SAVE; their states are recorded with domain::recordFxPluginState. Their PRESETS are
// the tracks' (presetFxSlot): a load replaces the slot's instance and names the new state and preset
// (EffectSlot::plugin.preset) with domain::setFxPluginState, one undo step, the state from before recorded first. A
// preset reference that changes alone mounts the slot again only when it has no state (the preset is its sound then),
// as for a track. Message thread.
//
// RENDER AUDIO hosts its own instances of the plug-ins (domain::render::OfflineRender) from what forRender() gives it:
// this host's libraries, the binaries the slots run, and the states as the user hears them now.
#pragma once

#include "app/ChangeGate.h"
#include "app/PluginPresets.h"
#include "domain/PluginFiles.h"
#include "domain/Recorder.h"
#include "domain/Render.h"

#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/LibraryLoader.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginTracks.h"
#include "plugin/scan/Scanner.h"
#include "services/store/Bundle.h"

#include "base/Limits.h"
#include "engine/fx/FxSlotState.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace edit
{
class CommandBus;
}
namespace model
{
struct EffectSlot;
struct MidiScale;
struct Project;
}
namespace engine::bridge
{
class EngineBridge;
}

namespace app
{
class Document;

class PluginHost
{
public:
    struct Options
    {
        plugin::scan::ScanOptions scan; // probe executable, cache file
        std::vector<std::string> searchPaths = plugin::scan::Scanner::defaultSearchPaths();
        std::vector<std::string> lv2Paths;
        float dspCeiling = 0.0f; // 0 disables the load check; otherwise fraction of one audio period.
        int maxActive = 0;      // 0 disables the count check.
        std::function<float()> audioLoad;
        bool background = true;                                              // scan on a worker thread
        std::uint32_t autosaveMs = 2000;                                     // how often changed states are written
        std::string installFolder;                                           // shown where to put .clap files
        presets::Root presetsFolder; // the user presets' root (app/PresetsRoot.h, "Plugins")
        std::string sessionFolder; // the session store ("" = one in the temp directory: tools, tests)
        // The open project's autosave copy (null or empty: none). It holds the recordings of frozen tracks that the
        // project's own bundle may lack (frozen since its last SAVE, then restored from the copy).
        std::function<std::filesystem::path()> autosaveCopy;
        // Silent blocks a plug-in runs on the message thread before the engine gets it (plugin::host::BringUp), so its
        // first blocks' work stays off the audio thread. 0 = none.
        int warmUpBlocks = 0;
        // Paced loading (`plugin_load_pacing=1`): a CLAP binary is read through, opened and
        // locked in the background first (plugin::clap::LibraryLoader at `pace`; the current and queued scenes'
        // binaries prioritised). At most `mountsPerFrame` ready slots of the current scene are newly mounted a frame
        // (0 = no limit). The queued scene's ready slots and the new window's stored slots come up together.
        // Off: the message thread opens a binary when a slot first needs it, and every slot
        // is mounted in the frame it is needed. LV2 plug-ins are opened as before either way.
        bool pacedLoading = false;
        plugin::clap::LibraryLoader::Pace pace;
        int mountsPerFrame = 2;
        const base::threads::ThreadMap* threads = nullptr; // the loader thread's scheduling (its Worker role)
    };
    using BundleDir = std::function<std::filesystem::path()>; // the open project's bundle (empty = none yet)

    // `registry` outlives the engine bridge too: a plug-in released by a message still in the bridge's queues runs
    // its library's code.
    PluginHost(plugin::clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
               edit::CommandBus& bus, BundleDir bundle, Options options);
    ~PluginHost(); // waits for a running scan; releases every plug-in (the engine must no longer render them)
    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;

    // The UI frame: current / queued scene (0-based, −1 = none) from the engine's feed.
    void frame(std::uint32_t nowMs, int currentScene, int queuedScene);
    // Writes the changed states now into the session store (autosave; `settle`: with the edits still queued for the
    // audio thread, as at shut-down); the number written.
    int save(bool settle = false);
    // A copy or a history entry must name the latest sound. On failure the caller keeps the original.
    base::Result<int> saveForEdit(plugin::host::StatePlace place) { return saveInto(true, place); }
    // True once the current project has been reconciled and every requested slot has mounted or failed.
    bool projectReady() const noexcept;
    // A user SAVE / SAVE AS / CREATE NEW into `bundle` (app::Document's before-save hook): the changed states are
    // written now and their ids recorded in the project, so the chunks the save writes name them. A state that could
    // not be written fails it (the save must not write a project naming a state that is not there); the ones written
    // before it are recorded.
    base::Result<void> saveFor(const std::filesystem::path& bundle);
    // What the bundle's plugins/ holds after a save of `project` (app::Document's companions hook): every state it
    // names, each from where it is now (the session store, else the bundle's own).
    services::store::Folder companions(const model::Project& project) const;
    // The same for a worker, which reads the states to check them: needs nothing of this host. `bundle`: the project's own.
    using Companions = std::function<services::store::Folder(const model::Project&, const std::filesystem::path& bundle)>;
    Companions companionsOnWorker() const;
    // What a save, or a package, copies the files that the plug-ins play from (domain/PluginFiles.h).
    domain::pluginFiles::Sources fileSources(bool all) const;
    // The Document's save hooks: saveFor(), companions() and fileSources() (detach() before this host goes).
    void attach(Document& document);
    void detach(Document& document);
    // The states: written into the session store, read from it and then from the bundle's plugins/.
    plugin::clap::StateStore store() const;
    void rescan(); // probe the search path again (a plug-in was installed)
    // RENDER AUDIO: what a render of `copy` (a copy of the open project, taken now) needs to host its plug-ins as the
    // user hears them. Every PLUGIN track's and PLUGIN FX slot's state id in `copy` becomes that of the slot's state
    // now, as a save would record it (a live plug-in that changed is saved now; the slot keeps those bytes for the
    // autosave, nothing is written): the render reads those bytes from memory, any other state from the bundle's store.
    // A binary is the one the live slot runs, else the scan's. Use it at once (it refers to this host's scan).
    domain::render::Plugins forRender(model::Project& copy);

    // Before a plug-in leaves its slot for another or none (SELECT PLUGIN, SELECT EFFECT PLUGIN): its live state, with
    // the turns since the last autosave, recorded in the project without an undo step, so the step that replaces it
    // brings them back. (A TRACK TYPE or FX type change does the same by itself: the slot keeps its plug-in.)
    void keepTrackState(int scene, int track);
    // The player chose this instrument for the track just now: once it runs, the keys it names go on the pads of a
    // track without a scale of its own, and one that hears the live input says so. Projects, undo and pastes keep the pads they have.
    void trackPluginChosen(int scene, int track);
    // The pad map the names of the track's instrument give (null: it names no keys, or has not run yet).
    const model::MidiScale* padMap(int scene, int track) const;
    // True while the live effect still matches the current document and its requested sound.
    bool currentFx(int scene, int slot, int track) const;
    // Whether (scene, track)'s instrument (or `incoming`) can be brought back. A new edit also checks the DSP and
    // active plug-in limits (checkSelection, with `alsoActive` instruments the same edit brings live in other scenes);
    // undo and redo (`history`) only that the instrument loads, as recall does.
    base::Result<void> canThaw(int scene, int track, int requested, const model::PluginInstrument* incoming,
                               bool history = false, int alsoActive = 0);
    // What the last check of instruments to bring back (Unfreeze, its undo or redo) could not restore ("" = none).
    const std::string& thawWarning() const noexcept { return thawWarning_; }
    // +1 each time the bus checks instruments to bring back: whether lastError() / thawWarning() are about the last
    // edit.
    std::uint32_t instrumentChecks() const noexcept { return instrumentChecks_; }
    // Told what that check says, whichever way the edit came (a view, UNDO / REDO, a controller's keys, a paste): why
    // it refused the edit, or what the edit it let through did not restore. UI thread, as the bus.
    using Notice = std::function<void(const std::string&)>;
    void setNotice(Notice n) { notice_ = std::move(n); }
    base::Result<std::string> freezeState(int scene, int track, domain::render::Plugins* print = nullptr);
    // The open project's bundle (empty: never saved), and its autosave copy (empty: none; it may not exist).
    std::filesystem::path bundle() const { return bundle_ ? bundle_() : std::filesystem::path{}; }
    std::filesystem::path autosaveCopy() const
    {
        return opt_.autosaveCopy ? opt_.autosaveCopy() : std::filesystem::path{};
    }
    // True while the effect's slot still holds an instance of the plug-in the document names: live, or taking the
    // previous instance down / bringing a preset's fresh one up (a preset browser re-lists it right after a load).
    bool fxPresetSlotOpen(int scene, int slot, int track);
    void keepFxState(int scene, int slot, int track); // FxSlot order: FX1, FX2, SEND, MASTER
    // Tracks `a` and `b` of `scene` exchanged lanes (EngineSync's exchange hook): their mounted plug-ins, instrument and
    // FX1 / FX2 effects, move with them (PluginTracks::exchange, PluginFxSlots::exchange), so the next reconcile finds
    // each where the project now has it.
    void exchange(int scene, int a, int b);

    // For new user selections. Project recall, undo, render and preset replacement keep their normal paths.
    // `alsoActive`: instruments the same edit brings live in other scenes (the playing and the queued one).
    base::Result<void> checkSelection(int scene, bool replacing, int requested = 1, int alsoActive = 0) const;
    // MOTION RECORD of the plug-ins of a track, instrument and inserts (the SEND and MASTER ones belong to none).
    // takeMotion: once a UI frame, after frame(): what the player moved on those of `scene` since the last call
    // (Instance::takeMoved); moves in another scene are dropped. setMotionRest: domain::Recorder's onLive and
    // onTakeOver for a plug-in parameter's lane.
    using Moved = std::function<void(int track, const domain::PluginTarget& target, double value)>;
    void takeMotion(int scene, const Moved& moved);
    void setMotionRest(int scene, int track, std::string_view key, plugin::clap::Instance::MotionRest why, bool on);
    bool keepsNote(int scene, int track, int played, int held); // domain::NoteKeeper: what the instrument says

    bool audioLoadHigh() const; // UI redraws use the latest audio period's DSP load.
    void scanAtBoot() { startScan(false); } // synchronous, before audio starts
    void requestScan() { startScan(opt_.background); } // first use if boot skipped the scan
    std::uint64_t scanGeneration() const noexcept { return scanGeneration_; }        // +1 per finished scan
    // Paced loading's loader (null when off): what it has read, opened and locked, and how.
    const plugin::clap::LibraryLoader* loader() const noexcept { return loader_.get(); }
    const plugin::scan::Scanner* scanner() const noexcept { return scanner_.get(); } // the last finished scan
    const std::string& installFolder() const noexcept { return opt_.installFolder; }
    std::function<std::string()> findInstallFolder; // where it is now: a stick goes and comes
    void followInstallFolder()
    {
        if (findInstallFolder)
            opt_.installFolder = findInstallFolder();
    }
    const std::vector<std::string>& searchPaths() const noexcept { return opt_.searchPaths; }
    const plugin::scan::AbiPolicy& abi() const noexcept { return opt_.scan.abi; } // what a plug-in must be to run here

    bool scanned() const noexcept { return scanner_ != nullptr; }
    // Whether a plug-in's program from `folder` is loaded: a stick that holds one cannot be unmounted.
    bool loadedFrom(const std::filesystem::path& folder) const;
    bool scanning() const noexcept { return worker_.joinable(); }
    plugin::host::PluginTracks& tracks() noexcept { return tracks_; }
    plugin::host::PluginFxSlots& fx() noexcept { return fx_; } // PLUGIN FX slots (engine::fxbank slot order)
    const std::string& lastError() const noexcept { return lastError_; }

    // PRESETS: the library and the slot of (scene, track)'s PLUGIN instrument (null: no live plug-in there). The slot
    // acts on whatever that track holds when it is used: callers check the plug-in is still the one they listed.
    const PluginPresets& presets() const noexcept { return presets_; }
    std::unique_ptr<PresetSlot> presetSlot(int scene, int track);
    // The same for the PLUGIN FX slot `slot` (FxSlot order: FX1, FX2, SEND, MASTER) of `track` (inserts) in `scene`.
    std::unique_ptr<PresetSlot> presetFxSlot(int scene, int slot, int track);

private:
    // The live plug-in in `insert` (-1: the instrument) of (scene, track), or null.
    plugin::clap::Instance* liveInsert(int scene, int track, int insert) noexcept;
    // What the plug-ins of `scene` asked to have forgotten (params.clear): the project's references go, as undo steps.
    void clearParams(int scene);
    // The keys the instruments of `scene` name (clap.note-name), read anew when they change: onto the pads of a track
    // that was just given its instrument, and of one that still has them as the last names gave them.
    void readInstruments(int scene);
    // Paced loading: whether a slot of `scene` that needs `ref`'s binary is mounted this frame (its binary loaded by
    // the loader, or failed to; a mount left for this frame). Always true when paced loading is off.
    bool readyToMount(const plugin::host::PluginRef& ref, int scene);
    struct Mounted
    {
        std::string id, state; // what the slot was mounted from ("" id = nothing)
        bool failed = false;   // the mount failed (retried after the next scan)
        std::uint64_t scan = 0;
        bool bypass = false; // the BYPASS the slot has (a change alone does not mount again)
        std::string preset;  // the preset reference it has (a change alone mounts again only without a state)
        bool matchesFx(const model::EffectSlot& fx) const;
    };
    class TrackSlot;
    class FxSlot;
    void startScan(bool background);
    void adoptScan();
    // False when the project was replaced (OPEN, CREATE NEW) since the last frame: the slots still hold the one before;
    // its held states are dropped.
    bool sameProject();
    // Tells the plug-ins where the project's own files are. When it got another name, those that play files of it are
    // mounted again, from there; and after a save, those that were mounted while it had the project's files away.
    void followBundle(bool same);
    void reconcile();
    // The changed states into the session store, their ids into the project (`settle`: Instance::saveSettledState).
    base::Result<int> saveInto(bool settle, plugin::host::StatePlace place = {}); // the first failure, the rest tried
    // The session store keeps exactly the states the project names (copied from the bundle when only there).
    void adoptSession();
    void reconcileFx(const plugin::clap::StateStore& store);
    void keepFxState(int scene, int engineSlot, int slot, int track);
    // The bytes of `stateId` while held (put into `store` first when there is one now: then null).
    const std::vector<std::byte>* heldFor(const std::string& stateId, const plugin::clap::StateStore& store);
    void recordFxStates(plugin::host::StatePlace place);
    std::filesystem::path bundleStore() const; // the bundle's plugins/ ("" = no bundle yet)
    // A preset's state: put into the open store (else held); its content id ("" for no state).
    std::string keep(const std::vector<std::byte>& state);
    base::Result<void> commitPreset(int scene, int track, std::vector<std::byte> before,
                                    std::unique_ptr<plugin::clap::Instance> fresh, std::vector<std::byte> after,
                                    std::string ref, std::string_view label, model::PresetMark mark);
    base::Result<void> commitFxPreset(int scene, int engineSlot, std::vector<std::byte> before,
                                      std::unique_ptr<plugin::clap::Instance> fresh, std::vector<std::byte> after,
                                      std::string ref, std::string_view label, model::PresetMark mark);

    edit::CommandBus& bus_;
    plugin::clap::DsoRegistry& registry_;
    BundleDir bundle_;
    Options opt_;
    plugin::host::PluginTracks tracks_;
    PluginPresets presets_;
    std::unordered_map<std::string, std::vector<std::byte>> held_; // content id → state without a committed store
    std::array<std::array<Mounted, base::kTracks>, base::kScenes> mounted_ {};
    plugin::host::PluginFxSlots fx_;
    std::array<std::array<Mounted, engine::fxbank::kFxSlots>, base::kScenes> mountedFx_{};
    std::unique_ptr<plugin::scan::Scanner> scanner_;
    std::uint64_t scanGeneration_ = 0;
    std::thread worker_;
    std::mutex scanMutex_;
    std::unique_ptr<plugin::scan::Scanner> scanned_; // a finished background scan (under scanMutex_)
    std::atomic<bool> scanDone_{false};
    std::uint32_t savedMs_ = 0;
    bool waitingForMount_ = false;
    bool adopted_ = false; // the session store has adopted the project
    std::filesystem::path filesIn_; // the bundle that followBundle() told of
    bool saved_ = false; // since then
    int currentScene_ = -1, queuedScene_ = -1; // the engine's, as of the last frame()
    std::string lastError_;
    std::string thawWarning_;
    std::uint32_t instrumentChecks_ = 0;
    Notice notice_;
    std::uint64_t project_; // the bus's generation the slots were reconciled with
    std::unique_ptr<plugin::clap::LibraryLoader> loader_; // paced loading (Options::pacedLoading)
    ChangeGate<5> reconcileGate_;                         // reconcile() walks every plug-in place of every scene
    int mountsLeft_ = 0;                                  // of this frame's reconcile (Options::mountsPerFrame)
    std::vector<plugin::clap::ParamValue> moved_;         // takeMotion()'s
    struct TrackInstrument;
    std::unordered_map<int, TrackInstrument> instruments_; // by place (scene × tracks + track)
};
} // namespace app
