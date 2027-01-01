// One CLAP plug-in instance and the host side of it (plan §10.2; rewrite of PR #16's ClapAudioNode without JUCE).
//
// Lifecycle  Created → Inited (create) → Activated (activate(sr, 1, 64)) → Processing (audio thread, on demand).
//            The thread of every call is checked: main thread = the thread that created the instance (create, init,
//            activate, deactivate, destroy, state, presets, parameter info, on_main_thread, timers, screen); audio
//            thread = the thread that runs process() (start_processing on the first render after a wake, process,
//            reset, stop_processing when the plug-in may sleep). A host call made on the wrong thread is counted
//            (hostThreadViolations, tests require 0); so is a host callback the plug-in makes on the wrong thread
//            (pluginThreadViolations).
//
// Sleep      process() status: CONTINUE keeps a transport-aware plug-in running during PLAY, even in silence.
//            A CONTINUE plug-in may also request processing again from its current process call.
//            Otherwise, it sleeps after kIdleBlocks quiet blocks with no note held. For effects,
//            CONTINUE and TAIL also wait out processing latency and the reported tail.
//            CONTINUE_IF_NOT_QUIET sleeps after one quiet block with no note held; TAIL after the tail extension's
//            frames of quiet; SLEEP at once. Notes, edits, state loads, transport starts, request_process and
//            non-silent routed input wake it on the audio thread. A plug-in whose start_processing fails is not asked again
//            until it is activated again: silent, given no notes, its edits and requested flushes delivered by
//            params.flush on the audio thread (active, not processing); idle() logs it once.
//
// Detach     The block that lets go of the audio thread (restart, unmount) chokes the notes the plug-in holds, so a
//            note whose note-off is dropped while it is detached is not left held after attach(). A block that calls
//            into a plug-in that is not processing (start_processing, or the flush of one that cannot start) holds the
//            audio side for that call, so the main thread's detach waits for it. An instance destroyed or deactivated
//            while still processing (installed in an engine that is torn down) is stopped by that call, the calling
//            thread being its audio thread for it.
//
// Restart    request_restart (any thread), and the rescans that need it (audio ports, note ports, latency while
//            active): idle() detaches the audio side (a lock-free handshake: the next render fades the block out
//            and calls stop_processing), deactivates, re-queries ports / note dialect / parameters,
//            re-activates with a valid layout and re-attaches (the first block fades in). An invalid layout leaves
//            it detached until a later restart succeeds. An instance the audio thread is not using detaches at once.
//
// Parameters The info list and a value cache (main thread). Host edits are queued to the audio thread as gesture
//            begin / value / end events (frame 0 of the next block); the plug-in's own output events update the
//            cache (no mirror instance). An instance that is not active is flushed on the main thread directly.
//            What the engine plays (syncClips) never enters the cache, which keeps the own value: the one the player
//            or a preset last set. Below, in the order they win: the own value, a held step lock, a MOTION RECORD lane;
//            the MOD MATRIX's offset goes on top of the winner. When one stops, the plug-in gets the next one again. A
//            save holds the own values (clipBases).
//
// Touch      From an accepted PARAM_GESTURE_BEGIN of the plug-in to its END the player holds that parameter: step
//            locks, lanes and offsets let go of it where it is, the values it reports are its own values, and a finger
//            that rests goes on counting as a move (takeMoved). They come back a UI frame after the END, by when a
//            recording has its last value. The end of the screen, a restart and a loaded state or preset end a gesture
//            whose END never comes. A value reported outside a gesture while automation plays the parameter is taken
//            for its echo.
//
// State      saveState() asks the plug-in for its clap.state (or writes params-v1 from the cache). Host edits still
//            queued for the audio thread are not in a plug-in's own state until the block (or flush) that takes them
//            has returned: the edits are counted (queued on the main thread, delivered by the audio thread after that
//            call), and a save taken while some are undelivered keeps the dirty flag, so the next autosave writes
//            them. An explicit save (SAVE, a user preset) uses saveSettledState(): it waits a bounded time for the
//            audio thread to deliver them, and if it does not (detached, nothing renders), a temporary inactive
//            instance of the plug-in takes the state and the undelivered values by a main-thread flush (as CLAP
//            allows for an inactive plug-in; PR #16's state editor) and its state is the one saved.
//            The value cache holds whichever came last: a value the plug-in reports, or gives at a rescan, counts only
//            once it has taken the host's edits of that parameter (queuedAfter). One passed over is read again then
//            (readBack_): the plug-in may have changed the value in the block that took the edit.
#pragma once

#include "base/PluginClips.h"
#include "base/Result.h"
#include "base/TrackFeed.h"
#include "base/rt/SpscQueue.h"
#include "base/rt/TimingHistogram.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"
#include "plugin/clap/Events.h"
#include "plugin/clap/NamedFiles.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/clap/SampleMenu.h"
#include "plugin/clap/Steps.h"

#include <clap/host.h>
#include <clap/plugin.h>
#include <clap/process.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct clap_plugin_params;
struct clap_plugin_state;
struct clap_plugin_audio_ports;
struct clap_plugin_note_ports;
struct clap_plugin_latency;
struct clap_plugin_tail;
struct clap_plugin_timer_support;
struct clap_plugin_render;
struct sixteen_plugin_transpose;
struct sixteen_plugin_track_input;

namespace plugin::lv2 { struct Description; }

namespace plugin::clap
{
class DsoRegistry;
class Dso;

enum class Role : std::uint8_t { Instrument, Effect };
enum class Lifecycle : std::uint8_t { Created, Inited, Activated, Processing };

struct HostInfo
{
    std::string name = "DriftOS";
    std::string vendor = "hdslave";
    std::string url = "https://github.com/hdslave/DriftOS";
    std::string version = "2.0.0";
};

struct PluginInfo
{
    std::string id, name, vendor, version, description, path;
    std::vector<std::string> features;
    bool instrument = false, effect = false;
};

struct ParamInfo
{
    clap_id id = 0;
    std::string name, module;
    double minValue = 0.0, maxValue = 1.0, defaultValue = 0.0;
    std::uint32_t flags = 0;
    void* cookie = nullptr;
    bool stepped() const noexcept;
    bool readOnly() const noexcept;
    bool hidden() const noexcept;
    bool assignable() const noexcept;
};

// Last two distinct user edits. Keep each in its slot until a newer edit displaces the older one.
struct RecentParams
{
    std::array<clap_id, 2> ids{CLAP_INVALID_ID, CLAP_INVALID_ID};
    std::size_t newest = 1;
    void remember(const ParamInfo& param) noexcept;
};

// The audio ports as the host uses them: the main input / output (1 or 2 channels) carry track or live audio. Every
// other input gets the track the plug-in asks for (org.sixteen.track-input/1) or silence, every other output a
// discarded buffer.
struct PortLayout
{
    std::uint32_t inChannels = 0;  // main input channels (0 = none)
    std::uint32_t outChannels = 2; // main output channels
    int mainIn = -1, mainOut = 0;  // port indices
    int declaredIn = -1;           // the main input as declared: mainIn, or an instrument's that gets nothing
    std::vector<std::uint32_t> inputs, outputs; // channel counts of every port
};

// The fields of the "plugin process" line an instance logs when it is unloaded or the app exits, from its process()
// times: n, p99_us, p999_us and max_us.
void describeProcessTiming(const base::rt::TimingHistogram& t, char* out, std::size_t size) noexcept;

class Instance
{
public:
    static constexpr int kIdleBlocks = 3450; // ≈ 5 s of quiet at 64 frames / 44.1 kHz before a CONTINUE plug-in sleeps
    static constexpr float kQuiet = 1.0e-6f;

    // Main thread. Loads the binary through `registry` (kept loaded), creates and inits plug-in `pluginId` (empty =
    // the first one). Fails with a user-facing reason (not found, init failed, unusable audio ports for `role`).
    static base::Result<std::unique_ptr<Instance>> create(DsoRegistry& registry, const std::string& path,
                                                          const std::string& pluginId, Role role,
                                                          const HostInfo& host = {});
    ~Instance(); // main thread (the audio thread no longer uses it): stop, deactivate, destroy
    Instance(const Instance&) = delete;
    Instance& operator= (const Instance&) = delete;

    // ---- main thread ----
    const PluginInfo& info() const noexcept { return info_; }
    Role role() const noexcept { return role_; }
    Lifecycle lifecycle() const noexcept;
    // The track it is on, counted from 1; 0 = a SEND or MASTER slot. activate() tells a plug-in that listens to tracks
    // (org.sixteen.track-input/1). One that is active learns of a move (SWAP TRACK) once it rests: idle() restarts it.
    void setTrack(int own) noexcept { ownTrack_ = own; }
    base::Result<void> activate(double sampleRate, std::uint32_t maxFrames = engine::kBlockFrames);
    void deactivate();
    bool active() const noexcept { return activated_; }
    // Before the engine has it (active, never installed, no other thread calling it): `blocks` silent blocks on this
    // thread, which is marked as the audio thread meanwhile (CLAP lets a host mark any thread, the main thread
    // included, while no other thread is it). start_processing, process() with no events, a stopped transport and no
    // steady time, stop_processing: what a plug-in leaves to its first blocks (lazy set-up, the first touch of its buffers,
    // start_processing's own work) happens here, not on the audio thread; the audio thread starts it again on demand.
    // The output is dropped; parameter values it reports reach the cache as process() hands them on; a request_process
    // it makes is dropped. start_processing still runs on the audio thread when it wakes. False when it did not run
    // (an LV2 adapter, not active, processing, restarting, notes or a refused start: the audio thread asks it again).
    bool warmUp(int blocks);
    // The main-thread pump (the UI frame): on_main_thread, rescans, restart, timers, value cache.
    void idle(std::uint32_t nowMs);
    void requestRestart() noexcept; // as the plug-in's request_restart
    // Asks the audio side to let go (the next render fades out and stops processing). True once it has: the
    // instance can then be uninstalled without its stop_processing ever running off the audio thread. attach()
    // undoes it.
    bool detach() noexcept { return detachForMainThread(); }
    void attach() noexcept;
    bool restartPending() const noexcept { return restartRequested_.load(std::memory_order_acquire) || restarting_; }
    std::uint32_t restarts() const noexcept { return restarts_; }

    const RecentParams& recentParams() const noexcept { return recent_; }
    void restoreRecentParams(const RecentParams& recent) noexcept { recent_ = recent; }
    const std::vector<ParamInfo>& params() const noexcept { return params_; }
    const ParamInfo* param(clap_id id) const noexcept;
    double value(clap_id id) const noexcept; // the cache (host edits and the plug-in's output events)
    std::string valueText(clap_id id, double value) const;
    // A host edit: gesture begin / value / end to the plug-in (queued). False = unknown, read-only or queue full.
    bool beginEdit(clap_id id) noexcept;
    bool edit(clap_id id, double value) noexcept;
    bool endEdit(clap_id id) noexcept;
    bool setValue(clap_id id, double value) noexcept;
    struct RtParamView
    {
        clap_id id = 0;
        void* cookie = nullptr;
    };
    // Audio thread: lock-free lookup of a parameter's cookie from the latest published ParamSnapshot.
    bool rtParam(clap_id id, RtParamView& out) const noexcept;
    const lv2::Description* lv2Description() const noexcept { return lv2Description_; }
    // clap.note-name: the plug-in's keys with a name of their own, in its order (a name for every key is left out).
    // Read after init and again when it says that they changed: noteNamesSerial() counts the readings.
    struct NoteName
    {
        int key = 0;
        std::string name;
    };
    const std::vector<NoteName>& noteNames() const noexcept { return noteNames_; }
    std::uint32_t noteNamesSerial() const noexcept { return noteNamesSerial_; }
    // What the plug-in asked the host to forget with params.clear since the last call: the references the project keeps
    // to a parameter (`flags`: CLAP_PARAM_CLEAR_*). Its queued edits are dropped here (CLAP_PARAM_CLEAR_ALL).
    struct ParamClear
    {
        clap_id id = CLAP_INVALID_ID;
        std::uint32_t flags = 0;
    };
    std::vector<ParamClear> takeParamClears() { return std::exchange(paramClears_, {}); }
    // Main-thread producer: the audio thread can only increase the room left during a batch of edits.
    bool hasEditRoom(std::size_t count) const noexcept
    {
        return ! activated_ || count <= toAudio_.capacity() - toAudio_.sizeApprox();
    }
    bool editsPending() const noexcept { return toAudio_.sizeApprox() != 0; }
    std::uint32_t paramsChanged() const noexcept { return paramsSerial_; } // bumps on rescans and value changes
    // MOTION RECORD (the UI frame, after idle()): the parameters the player moved since the last call, each with its
    // latest value, whatever moved it: a host edit (edit(): the encoders, HOME, a mapped controller, the XY surface) or
    // the plug-in itself (its screen). One a finger rests on is in every call. A stepped one that has come back to where
    // it was is in it twice, where it went first: a button that springs back was pressed. Not what the plug-in reported
    // with CLAP_EVENT_DONT_RECORD, nor what a preset or a state set.
    void takeMoved(std::vector<ParamValue>& out);
    // A finger rests on (left) a control of `id` that is not the plug-in's own gesture: the host's XY surface, a /1
    // screen. releaseHolds: it left them all.
    void holdMoved(clap_id id);
    void releaseHold(clap_id id) noexcept { std::erase(holds_, id); }
    void releaseHolds() noexcept { holds_.clear(); }
    // Whether the lanes of `id` rest: it is being recorded, or was moved with REC off (Live, Taken; domain::Recorder's
    // onLive and onTakeOver). A held step lock and the matrix go on.
    enum MotionRest : std::uint8_t { MotionLive = 1, MotionTaken = 2 };
    void setMotionRest(clap_id id, MotionRest why, bool on) noexcept;
    // The plug-in's screen closed: a gesture it does not end within a few UI frames is ended for it, or (startTouches)
    // when the screen opens again, before a new touch.
    void endTouches() noexcept { touchDrains_ = kTouchDrains; }
    void startTouches() noexcept
    {
        if (touchDrains_ > 0)
            settleTouches();
    }
    // The plug-in's own values (params.get_value; the cache where it gives none), in params() order.
    void pluginValues(std::vector<double>& out) const;
    // After input the plug-in handled on the main thread (org.sixteen.screen/1, which reports nothing to the host):
    // every parameter whose own value now differs from `before` (pluginValues() taken before the input) is taken into
    // the cache, marks the state dirty and, when writable, goes to the plug-in as a value after any host edit of it
    // still queued (PR #16: a touch supersedes a queued encoder turn). The number taken in; 0 when `before` does not
    // match the parameter list. `held`: a finger is on the screen (holdMoved).
    int adoptPluginValues(std::span<const double> before, bool held = false);

    // The plug-in's clap.state; for a plug-in without it but with params.flush, its writable parameters as PR #16's
    // params-v1 text (ParamsState.h), which loadState() applies: before activation by a main-thread flush, while
    // active as edits to the audio thread. Clears the dirty flag unless host edits were still undelivered (State).
    base::Result<std::vector<std::byte>> saveState();
    // The state with every host edit queued so far in it (State): waits up to `waitMs` for the audio thread to
    // deliver the undelivered ones, else saves through a temporary inactive instance. Blocks the calling (main)
    // thread for at most `waitMs` plus that instance's creation; returns at once when nothing is undelivered.
    static constexpr std::uint32_t kSettleWaitMs = 50; // ≈ 34 blocks of 64 frames at 44.1 kHz
    // A surface can supply its last absolute values if the audio queue has yet to admit them.
    base::Result<std::vector<std::byte>> saveSettledState(std::uint32_t waitMs = kSettleWaitMs,
                                                         std::span<const ParamValue> finalValues = {});
    // Host edits queued and not yet delivered by a process() or flush() that returned (State).
    bool editsUndelivered() const noexcept { return delivered_.load(std::memory_order_acquire) != queued_; }
    base::Result<void> loadState(std::span<const std::byte> bytes);
    // Use the preset's declared format, which may differ from the current plug-in's save format.
    base::Result<void> loadNativeState(std::span<const std::byte> bytes);
    base::Result<void> loadParamsState(std::span<const std::byte> bytes);
    // preset-load: a preset the plug-in's preset-discovery declared (kind FILE: `location` is the file; PLUGIN: the
    // plug-in's own, location unused). Re-reads the parameters afterwards; marks the state dirty.
    base::Result<void> loadPreset(std::uint32_t kind, const std::string& location, const std::string& loadKey);
    bool canLoadPresets() const noexcept; // it has preset-load
    bool canSaveState() const noexcept;
    // The player chose `file` for the plug-in, maybe the one it has: it can hold something else by now (NamedFiles.h).
    void fileChosen(const std::filesystem::path& file)
    {
        files_.erase(file);
        dirty_.store(true, std::memory_order_release);
    }
    bool missedCopies() const; // it does not play the project's copies (ProjectFiles::missedCopyOf)
    bool hasFilesIn(const std::filesystem::path& folder) const
    {
        return std::ranges::any_of(files_, [below = folder.string() + "/"](const auto& file)
                                   { return file.first.string().starts_with(below); });
    }
    bool hasNativeState() const noexcept { return stateExt_ != nullptr; }
    // LV2 state may change without a notification. Explicit snapshots also read clean instances.
    bool snapshotStateOnDemand() const noexcept { return dso_ == nullptr; }
    // Something to save: a host edit, a preset, the plug-in's mark_dirty, or an edit of its own that idle() took in.
    bool stateDirty() const noexcept { return dirty_.load(std::memory_order_acquire); }
    // The same for a save, which can come before the next idle(): with what the plug-in has reported by now.
    bool stateDirtyNow()
    {
        drainFromAudio();
        return stateDirty();
    }
    void clearDirty() noexcept
    {
        dirty_.store(false, std::memory_order_release);
        reread_.clear();
    }
    // Changes to what a save would hold (an edit, a preset, a loaded state, the plug-in's mark_dirty or a parameter it
    // changed itself), counted whether or not a save has cleared the dirty flag since.
    std::uint64_t stateChanges() const noexcept { return edits_.load(std::memory_order_acquire); }
    // The same, less the parameters it changed itself and reported as derived (OutputEvents::Param::derived): the
    // edits. A plug-in with its own state only; one without has its values marked dirty either way (stateDirty).
    std::uint64_t stateEdits() const noexcept
    {
        return edits_.load(std::memory_order_acquire) - derived_.load(std::memory_order_acquire);
    }
    // Controller messages (CC, program change, pitch bend, pressure) from MIDI IN delivered to the plug-in: one may
    // be behind a value it reported as derived (CLAP asks for DONT_RECORD for a parameter a MIDI CC moved). Counted
    // on the audio thread before the block that takes them, so seen here with the values that block reported.
    std::uint32_t liveControls() const noexcept { return liveControls_.load(std::memory_order_acquire); }

    // The render extension (false: the plug-in has none). Set before activate(): an instance in offline mode may
    // allocate in its audio-thread calls (CLAP's offline render), which APP_RT_CHECKS then allows for those calls.
    bool setOfflineRender(bool offline);
    std::uint32_t latency() const noexcept { return latency_; }
    // Audio thread, after process(): the tail extension's last answer in frames; -1 without the extension,
    // INT32_MAX for an infinite tail (CLAP: any answer of INT32_MAX or more).
    int tailFrames() const noexcept;
    NoteDialect noteDialect() const noexcept { return dialect_; }
    bool acceptsMidi() const noexcept { return midiToo_; }
    bool generatesNotes() const noexcept { return generatesNotes_; }
    const PortLayout& ports() const noexcept { return ports_; }
    double sampleRate() const noexcept { return sampleRate_; }

    const clap_plugin_t* plugin() const noexcept { return plugin_; }
    const void* extension(const char* id) const noexcept;
    const Dso& dso() const noexcept { return *dso_; }
    // The binary this instance runs in, as a key: its clap_entry in the loaded image, the same for every instance of
    // the file however its path was spelled (dlopen maps a file once); null for an LV2 plug-in, which the engine then
    // counts with every other LV2 plug-in as one.
    const void* library() const noexcept;
    DsoRegistry& registry() const noexcept { return *registry_; }
    const clap_host_t* host() const noexcept { return &host_; }
    const HostInfo& hostInfo() const noexcept { return hostInfo_; }

    // Host-extension notifications for the parts above the instance (remote controls, screen, presets).
    bool takeRemoteControlsChanged() noexcept { return remoteChanged_.exchange(false, std::memory_order_acq_rel); }
    // Both suggest_page and the encoder controls run on the main thread. A new
    // request for the same page matters after a manual encoder page change.
    clap_id suggestedPage() const noexcept { return suggestedPage_.load(std::memory_order_relaxed); }
    std::uint32_t pageSuggestionSerial() const noexcept { return pageSuggestionSerial_.load(std::memory_order_acquire); }
    bool takeRedrawRequest() noexcept { return redraw_.exchange(false, std::memory_order_acq_rel); }
    SampleMenu& sampleMenu() noexcept { return sampleMenu_; } // the host's BROWSE, asked for by the plug-in
    Steps& steps() noexcept { return steps_; }                // the track's steps, on the plug-in's own page
    const Steps& steps() const noexcept { return steps_; }
    bool takePresetLoaded() noexcept { return presetLoaded_.exchange(false, std::memory_order_acq_rel); }
    const std::string& presetError() const noexcept { return presetError_; }

    std::uint64_t hostThreadViolations() const noexcept { return hostViolations_.load(std::memory_order_relaxed); }
    std::uint64_t pluginThreadViolations() const noexcept { return pluginViolations_.load(std::memory_order_relaxed); }
    std::uint64_t processErrors() const noexcept { return processErrors_.load(std::memory_order_relaxed); }
    // Diagnostics (the app's audio_diagnostics): every instance times its plug-in's process() calls, two clock reads a
    // call, and logs them when it is destroyed. Set before instances process; off by default.
    static void setProcessTiming(bool on) noexcept { processTimingOn_.store(on, std::memory_order_relaxed); }
    // Read once the thread that runs process() is done with this instance.
    const base::rt::TimingHistogram& processTiming() const noexcept { return processTiming_; }
    bool onMainThread() const noexcept;
    bool onAudioThread() const noexcept;

    // ---- audio thread ----
    const engine::notes::PluginNotes& generatedNotes() const noexcept { return generated_; }
    void pushNote(const engine::notes::NoteEvent& e) noexcept; // this block's notes, in frame order
    // One block of ctx.frames: in = the main input (null = silence), out = the main output (written). false = the
    // plug-in did not run (asleep, detached, inactive): out untouched. tracks = where the other inputs of a plug-in
    // that listens to tracks get their sound (none: silence).
    bool process(const engine::BlockContext& ctx, const float* inL, const float* inR, float* outL, float* outR,
                 const base::TrackInputs& tracks = {}) noexcept;
    // Asks the plug-in which tracks it wants, without running it: true = one of them sounds (process() would wake it).
    bool hearsTracks(const base::TrackInputs& tracks) noexcept;
    // The engine's automation in this block (before process(), and before the block's notes reach the plug-in): the
    // track's step locks, MOTION RECORD lanes and matrix offsets of the plug-in in `insert` (Parameters, above). A lane
    // sends at most one value a block, at its start, and none while it stays where it is.
    void syncClips(const base::ClipBlock&, int insert) noexcept;
    double effectiveValue(clap_id id) const noexcept; // message thread, includes active clips and matrix offsets
    bool automated(clap_id id) const noexcept;        // message thread: something plays over its own value now
    // One value at `frame`, reported to the value cache like the plug-in's own changes (PARAM_VALUE; not used by the
    // engine, whose automation is syncClips). modulate = an offset in parameter units the plug-in applies on top without
    // storing it (PARAM_MOD; only for parameters whose flags have CLAP_PARAM_IS_MODULATABLE, checked by the caller on the
    // message thread).
    bool automate(clap_id id, double value, int frame = 0) noexcept;
    bool modulate(clap_id id, double amount, int frame = 0) noexcept;
    // TRANSPOSE as the plug-in's own (org.sixteen.transpose/1): it adds the value to every note it starts, so the
    // host leaves it out of the keys (any thread: a restart asks the plug-in again). setTranspose() keeps the value for
    // the next process() on, which hands it over first if the plug-in has not got it: a change, an activation, a
    // reset. An instance that is only fading out is given none, and so ends on the one it had.
    bool takesTranspose() const noexcept { return transposeExt_.load(std::memory_order_acquire) != nullptr; }
    void setTranspose(int semitones) noexcept { transpose_ = semitones; }
    bool sounding() const noexcept { return processing_.load(std::memory_order_relaxed) || notesHeld() > 0; }
    bool ringOutFinished() const noexcept
    {
        return ! processingNow() || releasedAndQuiet_.load(std::memory_order_acquire);
    }
    // start_processing failed (until the next activation): silent, still takes its parameters.
    bool startRefused() const noexcept { return startFailed_.load(std::memory_order_acquire); }
    bool processingNow() const noexcept { return processing_.load(std::memory_order_relaxed); }
    // [audio-thread] A sleeping plug-in is no longer rendered: when it is again, a transport that runs then wakes it.
    void leaveTransport() noexcept
    {
        if (audio_.load(std::memory_order_acquire) == Idle)
            transportPlaying_ = false;
    }
    // The engine stops running it for now (an FX slot's plug-in replaced by another scene's): stop_processing here,
    // on the audio thread, if it is processing; the next block that wakes it starts it again. Its queued edits wait.
    void stopNow() noexcept;
    // reset() of a processing plug-in, here on the audio thread (CLAP: active and processing): its buffers, voices and
    // tails cleared, its parameter values kept. Nothing when it is not processing.
    void resetNow() noexcept;
    std::uint64_t droppedEvents() const noexcept
    {
        return events_.dropped() + out_.dropped() + droppedNotes_ + droppedFromAudio_;
    }
    std::uint64_t droppedOutputEvents() const noexcept { return out_.dropped() + droppedFromAudio_; }

private:
    friend struct HostCallbacks;
    enum AudioState : std::uint8_t { Idle, Running, DetachRequested, Detached };
    struct ClipBase
    {
        std::atomic<double> value {0};
        // What automation sent last, and before that (NaN: nothing yet).
        std::atomic<double> effective {0}, before {std::numeric_limits<double>::quiet_NaN()};
        std::atomic<bool> played {false}, active {false};
        // A release is scheduled in syncClips before the plug-in receives it in process.
        std::atomic<std::uint64_t> release {0};
        bool playingAt(std::uint64_t completed) const noexcept
        {
            return active.load(std::memory_order_acquire) || release.load(std::memory_order_acquire) > completed;
        }
        std::atomic<std::uint8_t> rest {0}; // MotionRest bits (main → audio)
        // The plug-in's gestures of it, counted by the audio thread: odd while one is open. The main thread settles
        // each once it has taken its values; automation plays again from there.
        std::atomic<std::uint32_t> gesture {0}, settled {0};
        bool touched() const noexcept
        {
            return static_cast<std::int32_t>(gesture.load(std::memory_order_relaxed) -
                                             settled.load(std::memory_order_acquire)) > 0;
        }
        // It may be automation's value that is read back, not one the plug-in was given since it held `held`.
        bool echo(double read, double held, double range) const noexcept;
    };
    struct HeldClip
    {
        clap_id id = CLAP_INVALID_ID;
        int step = -1;
        double value = 0;
        bool latch = false;
    };
    std::array<HeldClip, base::kPluginLanes> clipHeld_ {};
    struct Offset { clap_id id = CLAP_INVALID_ID; double delta = 0; };
    std::array<Offset, base::kMatrixTargets> liveOffsets_ {};
    unsigned offsetsCount_ = 0;
    unsigned clipCount_ = 0;
    struct HeldMotion
    {
        clap_id id = CLAP_INVALID_ID;
        double value = 0;
        bool playing = false; // its lane plays in this block; else what comes below it is given back
        bool parked = false;  // the player holds it: nothing is sent, what the plug-in reports is its own value
        bool due = false;     // the plug-in may hold another value than `effective`: sent though it is the same
    };
    // The lanes that play, and parameters taken off a step lock by a finger (both axes of a pad).
    std::array<HeldMotion, base::kPluginLanes + 2> motionHeld_ {};
    unsigned motionCount_ = 0;
    std::uint32_t loadsSeen_ = 0;
    HeldMotion* motionOf(clap_id id) noexcept;
    bool playerGesture(const OutputEvents::Param&) noexcept; // audio: a BEGIN or END the plug-in reported (else false)
    std::uint64_t clipRevision_ = 0;
    bool clipSynced_ = false;
    std::uint64_t nextRelease_ = 1; // audio thread, one ticket for all releases in a block
    bool releasing_ = false;
    std::atomic<std::uint64_t> released_ {0}; // published after the plug-in takes that block
    bool clipActive(clap_id id) const noexcept;
    void cacheValue(std::size_t index, double value) noexcept;
    std::vector<ParamValue> clipBases() const;
    struct ParamSnapshot
    {
        struct Entry
        {
            clap_id id = 0;
            void* cookie = nullptr;
            std::shared_ptr<ClipBase> base;
            double low = 0, high = 1;
            bool stepped = false, writable = false;
            std::string symbol;
            std::uint64_t port = 0;
        };
        std::uint64_t plugin = 0;
        std::vector<Entry> entries; // sorted by id
        const Entry* find(clap_id id) const noexcept
        {
            const auto it = std::lower_bound(entries.begin(), entries.end(), id,
                [](const Entry& e, clap_id key) noexcept { return e.id < key; });
            return it != entries.end() && it->id == id ? &*it : nullptr;
        }
    };
    struct ScopedAudioCall
    {
        std::atomic<int>& counter;
        explicit ScopedAudioCall(std::atomic<int>& c) noexcept : counter(c)
        {
            counter.fetch_add(1, std::memory_order_seq_cst);
        }
        ~ScopedAudioCall() noexcept { counter.fetch_sub(1, std::memory_order_seq_cst); }
        ScopedAudioCall(const ScopedAudioCall&) = delete;
        ScopedAudioCall& operator= (const ScopedAudioCall&) = delete;
    };

    Instance() = default;
    void queryExtensions();
    base::Result<void> queryPorts();
    void queryNotePorts();
    void readNoteNames();
    void queryLatency();
    // Reads the parameters and their values again. `keepQueued`: a host edit still queued is the value (a rescan, a
    // restart); without it the plug-in's is (a load).
    void refreshParams(bool keepQueued = false);
    void publishSnapshot() noexcept;
    void pruneRetiredSnapshots() noexcept;
    bool waitForAudioQuiesce() noexcept;
    base::Result<std::vector<std::byte>> saveParamsState(std::span<const ParamValue> finalValues = {});
    // state.save; `delivered` = the edits delivered before it was called (an edit delivered during it may or may not
    // be in it).
    base::Result<std::vector<std::byte>> saveClapState(std::uint64_t& delivered);
    base::Result<std::vector<std::byte>> saveThroughCopy(std::span<const std::byte> live, std::uint64_t delivered,
                                                        std::span<const ParamValue> finalValues);
    void checkMain(const char* what) const noexcept;
    void checkAudio(const char* what) const noexcept;
    bool detachForMainThread() noexcept; // true when the audio side is detached (may need further idle() calls)
    void advanceRestart();
    void drainFromAudio();
    void dropEndedTouches();                // once a UI frame, before drainFromAudio(): a save drains between two
    void trackTouches();                    // the start of drainFromAudio()
    void settleTouches() noexcept;          // every gesture ends here, now
    void noteMoved(std::size_t index, double before); // for takeMoved(): it held `before` until now
    // Around the load of a state or preset: what the plug-in holds before it (empty: nothing is automated), and after
    // it, before refreshParams(), the own values it brought.
    std::vector<double> valuesUnderAutomation() const;
    void takeLoadedValues(std::span<const double> held) noexcept;
    void discardClearedParamEdits();
    void pumpTimers(std::uint32_t nowMs);
    bool queueParam(OutputEvents::Param::Kind kind, clap_id id, double value) noexcept;
    void report(const OutputEvents::Param& p) noexcept; // to the main thread (audio)
    void flushQueuedEdits() noexcept; // main, if inactive: what a failed restart left queued, before anything newer
    void prepareGestureReplay() noexcept; // main, before publishing the restarted activation
    void replayGestureBegins(std::uint32_t room) noexcept; // audio, before consuming the host edit queue
    // audio side
    bool startProcessing() noexcept; // claimed (Running): start_processing; false = refused (startFailed_)
    void stopProcessing() noexcept;
    void letGo() noexcept;        // Running → Idle, or Detached when a detach was asked meanwhile
    ProjectFiles* projectFiles() const; // null: its states name none
    void flushInstead() noexcept; // claimed: the edits and flush requests of a plug-in that cannot process
    void sendTranspose() noexcept; // claimed: set_transpose, before a process() that needs it (setTranspose)
    void dropEvents() noexcept;   // a block that does not reach the plug-in: its notes are not delivered, none held
    void sleepCheck(clap_process_status st, float peak, bool inputActive, std::uint32_t frames) noexcept;
    bool pushNote_(const engine::notes::NoteEvent& e, NoteDialect d) noexcept;
    void heldOn(std::int32_t noteId) noexcept;
    void heldOff(std::int32_t noteId) noexcept;
    void heldNone() noexcept { held_ = heldMore_ = 0; }
    int notesHeld() const noexcept { return held_ + heldMore_; }
    void oweRelease(engine::notes::NoteEvent e) noexcept; // a release this block's list had no room for

    DsoRegistry* registry_ = nullptr;
    Dso* dso_ = nullptr;
    Role role_ = Role::Instrument;
    PluginInfo info_;
    HostInfo hostInfo_;
    ProjectFiles::Files files_; // that its state names (main thread)
    bool missedFiles_ = false;  // it opened them while a save had the project's away
    clap_host_t host_ {};
    const clap_plugin_t* plugin_ = nullptr;
    const clap_plugin_params* paramsExt_ = nullptr;
    const clap_plugin_state* stateExt_ = nullptr;
    const clap_plugin_audio_ports* portsExt_ = nullptr;
    const clap_plugin_note_ports* notePortsExt_ = nullptr;
    const clap_plugin_latency* latencyExt_ = nullptr;
    const clap_plugin_tail* tailExt_ = nullptr;
    const clap_plugin_timer_support* timerExt_ = nullptr;
    const clap_plugin_render* renderExt_ = nullptr;
    std::atomic<const sixteen_plugin_transpose*> transposeExt_ {nullptr}; // an instrument's, checked (takesTranspose)
    std::atomic<const sixteen_plugin_track_input*> trackExt_ {nullptr}; // checked; null: it listens to no track
    int ownTrack_ = 0, ownTrackTold_ = 0; // setTrack(), and at the last activation (main thread)
    // Audio side: asks for the tracks it wants on its other inputs and fills routed_ with their last block from
    // `offset` on. True = one of them sounds.
    bool routeTracks(const base::TrackInputs& tracks, int offset, int frames) noexcept;
    const void* mainToken_ = nullptr;
    std::atomic<const void*> audioToken_ {nullptr};

    bool inited_ = false, activated_ = false;
    bool offline_ = false; // clap.render set to offline before activation
    bool renderOffline_ = false; // the host renders it offline (RENDER AUDIO), whether or not the plug-in took the mode
    const lv2::Description* lv2Description_ = nullptr; // valid for the lifetime of the adapter
    bool receivesTransport_ = true; // native CLAP receives transport, LV2 needs a time:Position input
    double sampleRate_ = 0.0;
    std::uint32_t maxFrames_ = engine::kBlockFrames;
    PortLayout ports_;
    bool generatesNotes_ = false;
    NoteDialect dialect_ = NoteDialect::None;
    bool midiToo_ = false;
    std::int16_t notePort_ = 0;
    std::uint32_t latency_ = 0;

    std::vector<ParamInfo> params_;
    std::vector<double> values_;
    std::unordered_map<clap_id, std::size_t> paramIndex_;
    std::unique_ptr<ParamSnapshot> snapshot_;
    std::vector<std::unique_ptr<ParamSnapshot>> retiredSnapshots_;
    std::atomic<const ParamSnapshot*> snapshotPub_ {nullptr};
    mutable std::atomic<int> inAudioCall_ {0};
    std::vector<clap_id> clearedParamIds_;
    std::vector<ParamClear> paramClears_;
    std::vector<NoteName> noteNames_;
    std::uint32_t noteNamesSerial_ = 0;
    std::atomic<bool> noteNamesChanged_ {false};
    std::uint32_t paramsSerial_ = 0;
    RecentParams recent_;
    // MOTION RECORD and the plug-in's gestures (Touch; main thread).
    static constexpr int kTouchDrains = 8; // UI frames a gesture still open when the screen closed may take to end
    struct Touch
    {
        clap_id id = CLAP_INVALID_ID;
        std::uint32_t gesture = 0; // ClipBase::gesture as last seen: odd = still open
        bool moved = false;        // it reported a value
    };
    std::vector<Touch> touches_;
    struct Moved
    {
        clap_id id = CLAP_INVALID_ID;
        double value = 0.0, from = 0.0; // now, and when takeMoved() was last called
        std::optional<double> press;    // where a stepped one was before it came back to `from`
    };
    std::vector<Moved> moved_;
    // The values a rescan found moved that no save has yet, with what each was before: the report of it can still come,
    // and is an edit though the cache has the value already.
    struct Reread
    {
        clap_id id = CLAP_INVALID_ID;
        double from = 0.0;
    };
    std::vector<Reread> reread_;
    std::vector<clap_id> holds_;
    int touchDrains_ = 0;
    std::uint32_t gesturesSeen_ = 0;
    SampleMenu sampleMenu_ {*this};
    Steps steps_ {*this};

    struct Timer
    {
        clap_id id;
        std::uint32_t period, next;
    };
    std::vector<Timer> timers_;
    clap_id nextTimer_ = 1;

    // Cross-thread flags (host callbacks may come from any thread).
    std::atomic<bool> restartRequested_ {false}, callbackRequested_ {false}, processRequested_ {false};
    std::atomic<bool> flushRequested_ {false};
    std::atomic<bool> rescanParams_ {false}, rescanNotePorts_ {false}, latencyChanged_ {false},
        tailChanged_ {true}, dirty_ {false}, remoteChanged_ {false}, redraw_ {false}, presetLoaded_ {false};
    std::atomic<bool> pluginEdited_ = false; // the plug-in's output events changed a value (audio → main)
    std::atomic<std::uint32_t> gestureChanges_ {0}; // a ClipBase::gesture changed (audio → main)
    std::atomic<std::uint32_t> loads_ {0};          // states and presets loaded while it runs (main → audio)
    std::atomic<std::uint64_t> edits_ {0};    // stateChanges()
    std::atomic<std::uint64_t> derived_ {0};  // of them, the plug-in's derived values alone (stateEdits())
    std::atomic<std::uint32_t> liveControls_ {0}; // liveControls() (audio → main)
    void noteStateChange() noexcept
    {
        edits_.fetch_add(1, std::memory_order_acq_rel);
        dirty_.store(true, std::memory_order_release);
    }
    std::atomic<bool> startFailed_ = false;  // start_processing failed since the last activate (audio → main)
    bool startFailLogged_ = false;
    std::atomic<clap_id> suggestedPage_ {CLAP_INVALID_ID};
    std::atomic<std::uint32_t> pageSuggestionSerial_ {0};
    std::string presetError_;
    mutable std::atomic<std::uint64_t> hostViolations_ {0}, pluginViolations_ {0};
    std::atomic<std::uint64_t> processErrors_ {0};
    bool restarting_ = false;
    bool restartActivationPending_ = false; // attempted restart failed, retry on the next request
    std::uint32_t restarts_ = 0;

    // Main ↔ audio.
    std::atomic<std::uint8_t> audio_ {Detached}; // Idle once active
    std::atomic<bool> processing_ {false};
    base::rt::SpscQueue<OutputEvents::Param, 512> toAudio_;
    struct Report
    {
        OutputEvents::Param param;
        std::uint64_t after; // the host edits delivered before it
    };
    base::rt::SpscQueue<Report, 512> fromAudio_;
    // Delivery of host edits (State): events pushed to toAudio_ (main) / taken by a process() or flush() that has
    // returned (audio; toAudio_ is FIFO, so the first `delivered_` pushed are the delivered ones). The values pushed
    // that a report still to be read may be older than, in order, the undelivered ones among them (main; reserved at
    // creation, pruned as they go).
    struct Queued
    {
        std::uint64_t seq; // queued_ after its push
        clap_id id;
        double value;
    };
    std::uint64_t queued_ = 0;
    std::atomic<std::uint64_t> delivered_ {0};
    std::uint64_t reportsRead_ = 0; // every report from before this many deliveries has been read (main)
    std::vector<Queued> queuedValues_;
    // The last value queued for `id` after the first `edits` events, or null (also for a cleared parameter: it never
    // arrives, discardClearedParamEdits).
    const Queued* queuedAfter(clap_id id, std::uint64_t edits) const noexcept;
    std::vector<Queued> readBack_; // edits that a value of the plug-in was passed over for (main)
    void readBackAfter(const Queued& edit);
    void readBack(std::uint64_t delivered);
    std::atomic<bool> releasedAndQuiet_ {false}; // a quiet block after the last voice's NOTE_END
    // The queue sequences of a gesture's begin and end. A restart replays a delivered begin if its end is
    // still pending, including an end already queued. Main retains the records until the audio thread delivers them.
    struct Gesture
    {
        clap_id id;
        std::uint64_t begin;
        std::uint64_t end = 0;
    };
    std::vector<Gesture> gestures_;
    // Main prepares this while detached. Audio consumes it ahead of pending values and ends after activation.
    std::array<clap_id, decltype(toAudio_)::capacity()> gestureReplay_ {};
    std::size_t gestureReplayAt_ = 0, gestureReplaySize_ = 0;

    // Audio side (written by the audio thread only).
    InputEvents events_;
    OutputEvents out_;
    engine::notes::PluginNotes generated_;
    NoteEcho noteEcho_;
    std::array<std::int32_t, 64> heldIds_ {};
    int held_ = 0, heldMore_ = 0; // ids in heldIds_, and the notes held beyond them
    static constexpr std::uint32_t kOwed = 32, kMidiChannels = 16;
    std::array<engine::notes::NoteEvent, kOwed> owed_ {}; // releases a full event list refused
    std::uint32_t owedCount_ = 0;
    std::uint32_t midiNoteChannels_ = 0;
    int voices_ = 0;
    bool noteEnded_ = false;
    bool fadeIn_ = false;
    bool transportPlaying_ = false;
    int transpose_ = 0;             // setTranspose()
    bool transposeUnsent_ = true;   // the plug-in was not told since its activation or reset (activate() sets it too)
    int transposeSent_ = 0;         // else the value it has
    int quietBlocks_ = 0;
    std::int64_t quietFrames_ = 0;
    std::uint32_t tailFrames_ = 0;
    std::int64_t steadyTime_ = 0;
    std::uint64_t droppedNotes_ = 0;
    std::uint64_t droppedFromAudio_ = 0;
    // Buffers of every port (activate() sizes them).
    std::vector<std::vector<float>> scratch_;
    std::vector<std::vector<float*>> inPtrs_, outPtrs_;
    std::vector<clap_audio_buffer_t> inBufs_, outBufs_;
    struct Routed
    {
        const float *left = nullptr, *right = nullptr;
    };
    std::vector<Routed> routed_; // per input port, the track it hears in this process(); null = none
    // Diagnostics, kept clear of the members process() uses on every call.
    inline static std::atomic<bool> processTimingOn_ {false};
    base::rt::TimingHistogram processTiming_; // written by the thread that runs process()
};
} // namespace plugin::clap
