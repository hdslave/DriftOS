// SAMPLING/EDIT and LIVE SAMPLING (sampling/Commands.md, SamplingView.h): the app's sampling session. It owns the
// capture hub (allocated on the first REC or arm, or when RETRO is on with LIVE SAMPLING open; installed in the
// engine's SamplingStage through the bridge), sends the session values the screens set (sampling.set) as the stage's
// ControlIds, and watches the hub's status once per frame: a finished take (sampling: Done; live: the status's
// FinishedTake records, noted the frame they appear and built once the ring holds the trailing beat, so REC again in
// that beat cannot lose one) is copied out of the ring, written to <library>/Recordings/ as a 16-bit WAV, decoded onto
// its track and assigned through domain/SampleEdits (one undo step). A live take is named as the stock unit names it
// (bpm<tempo>_<n>beat_<k>, liveName) and then reported to the LiveSampler (LiveTakeReady) so LOOP AFTER REC starts at
// the next boundary. The input monitor is on while SAMPLING/EDIT is open with an input as its SOURCE, or LIVE SAMPLING
// with INPUT MONITOR ON.
//
// A SAMPLING/EDIT take goes on when its screen is left, armed or recording, and lands on the scene and track of its REC
// (UiState::take shows it on every screen). Until it ends, another REC, a live arm or OVERDUB and a change of its SOURCE
// are refused, and a RESAMPLE take keeps the input monitor off: the master it records would have the input in it.
//
// LIVE SAMPLING is per track, as the engine's lanes (SamplingStage): each track has its input (live.source, sent as
// LiveInput before each arm), its arm in flight (its id, echoed by its lane), its NUDGE and its live take (LiveSlot:
// versions, OVERDUB layers, the track before the take), so takes on several tracks record and loop at once. A mono
// input's take is its ring channel (FinishedTake::side). While LIVE SAMPLING is open the engine's SOURCE (the monitor)
// is the screen's track's input; SAMPLING/EDIT's otherwise.
//
// A take stays "unsaved" (RECORDED TEMP., SMP-010) until it is saved or discarded: DISCARD puts the track's previous
// sample and slices back and removes an unchanged take only when no other pad or snapshot needs it.
// A take is already in Recordings/ before live.save, live.saveTrack or sampling.keep marks it saved.
//
// Takes own their slot (scene, track) — a take is the track's only while the track plays it:
//   - An unsaved take whose track no longer plays it (another sample loaded, the assignment undone) is not unsaved:
//     no badge, no DISCARD. The live take is then off its track: the LiveSampler stops its loop triggers.
//   - Protected: a slot with an unsaved take, or with a take on its way (SAMPLING in standby or recording, a live take
//     armed or recording, a finished one not on its track yet). The bus guard refuses any edit that replaces such a
//     slot's track or scene whole (a swap, a paste, a delete, an import, the undo or redo of one): the take would land
//     on, or be discarded over, another track. The UI's UNSAVED TAKE flags (HOME's swap guard) follow the unsaved ones.
//   - UNLOAD (LIVE SAMPLING) takes the live take off its own slot: the track's sample before the take comes back (the
//     take's file stays in Recordings/); a sample that has replaced the take since stays where it is. On another track
//     (live.unloadTrack) the track's sample leaves it, with any unsaved take there.
//   - OPEN, CREATE NEW and leaving to the boot menu wait for a take armed, recording or finishing, until it is on its
//     track. An unsaved take does not hold them: a new project forgets it, and its file is in Recordings/ already.
//     IMPORT SCENE waits only for a take in the scene it replaces, which the bus guard protects.
#include "app/views/track/TrackShared.h"

#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/SampleHost.h"
#include "app/views/track/SampleRender.h"
#include "base/Log.h"
#include "base/ZeroCrossing.h"
#include "base/os/File.h"
#include "base/os/Fpu.h"
#include "base/rt/CaptureHub.h"
#include "domain/LibraryFiles.h"
#include "domain/Projects.h"
#include "domain/SampleEdits.h"
#include "domain/SliceEdits.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/taps/LiveSampler.h"
#include "engine/taps/SamplingStage.h"
#include "engine/voice/stretch/StretchMode.h"
#include "gui/core/ScreenHost.h"
#include "gui/popups/SampleName.h"
#include "gui/widgets/Progress.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/AtomicWriter.h"
#include "services/store/InstallFile.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
namespace cap = base::capture;
namespace lib = services::library;
using engine::bridge::ControlId;
using gui::screens::SamplingSetting;

constexpr int kChunk = 4096;
// The toast of an arm or OVERDUB refused because another track records from another input pair.
constexpr const char* kOnePair = "Tracks recording at once must share one input pair, or one track";
// Take sequence numbers only grow: a is newer than b (wrap-safe).
bool newer(std::uint32_t a, std::uint32_t b) noexcept { return static_cast<std::int32_t>(a - b) > 0; }
// Ring length: the longest take plus room for PRE-ROLL, the input latency, a live take's margins (a beat either side:
// 2 × 4 s for a 64 s take at 15 BPM, the longest window with them) and the frames that come in until it is built.
constexpr double kRingSeconds = engine::taps::kMaxTakeSeconds + 16.0;

struct Take
{
    int scene = 0, track = 0;
    fs::path file;
    model::Playback playback; // the track before the take (DISCARD)
    model::SliceSettings slices;
    bool live = false;
    std::uint64_t snapshot = 0;
    std::string sample; // the take's sample id once it is on its track ("" = not yet)
    std::optional<domain::libraryFiles::FileSource> files {};

    void rememberFile()
    {
        auto current = domain::libraryFiles::inspectRecording(file);
        if (current)
            files = std::move(current).value();
        else
            files.reset();
    }

    bool unchanged() const
    {
        const auto current = domain::libraryFiles::inspectRecording(file);
        return current && files && current.value() == *files;
    }
};

struct LiveVersion
{
    std::string sample;
    fs::path file; // the recording made by this take, independent of a deduplicated model reference
};

struct OverdubLayer
{
    std::string previous, result;
};

// A track's live take as the session keeps it, from its build until it leaves the track (UNLOAD, another sample there,
// a newer take on the track, a new project): one per track, as the engine has a LiveSampler lane per track, so takes
// on several tracks are each live (NUDGE, NORMALIZE, OVERDUB, UNDO LAYER, their loop) at the same time.
struct LiveSlot
{
    int scene = -1; // −1 = none
    bool unsaved = false;
    std::string sample; // its sample id once on its track ("" = not yet)
    std::vector<LiveVersion> versions;
    std::vector<OverdubLayer> layers;
    std::uint32_t seq = 0; // the take's liveSeq (its lane's)
    std::int64_t length = 0, margin = 0;
    double bpm = 0.0;           // its tempo (its sidecar's, and its versions')
    model::Playback playback;   // its track before the take (UNLOAD)
    model::SliceSettings slices;
    bool refreshLoop = false;
};

struct SamplingPart : std::enable_shared_from_this<SamplingPart>
{
    explicit SamplingPart(Shared& s) : sh(s) {}
    ~SamplingPart()
    {
        if (activeEdit)
            activeEdit->progress.cancelled = true;
        if (hub != nullptr)
            hub->release();
    }
    SamplingPart(const SamplingPart&) = delete;
    SamplingPart& operator= (const SamplingPart&) = delete;

    Shared& sh;
    cap::CaptureHub* hub = nullptr; // our reference (the engine's slot holds its own)
    bool installed = false, projectResetPending = false;
    std::bitset<gui::screens::kSamplingSettings> pendingSettings;
    bool closePending = false, openPending = false;
    bool screenPending = false, monitorPending = false;
    bool monitorSent = false; // the input monitor as the engine has it
    std::array<float, gui::screens::kSamplingSettings> settings = gui::screens::kSamplingDefaults;
    std::uint32_t builtSeq = 0;
    // Finished live takes, each noted once by its seq: takes on several tracks finish in any order (a short one on
    // track 13 before a long one armed earlier on track 12), so a high-water mark would skip one. The last
    // 2 × kFinishedSlots noted are remembered (the slots hold kFinishedSlots records); takes up to forgotLiveSeq were
    // forgotten (a new project).
    std::uint32_t forgotLiveSeq = 0;
    std::array<std::uint32_t, 2 * cap::kFinishedSlots> notedLive {};
    std::size_t notedNext = 0;
    std::vector<cap::FinishedTake> finishedLive; // noted, waiting for their trailing beat, oldest first
    std::vector<Take> takes; // unsaved, one per (scene, track) at most
    std::array<LiveSlot, base::kTracks> liveSlots {};
    int newest = -1; // the newest live take's track (the last built): live.save, live.unload, the view's liveTrack
    bool namingLive = false, normalizing = false;
    bool editing = false;
    std::array<std::uint32_t, base::kTracks> builtOverdubSeq {}; // each lane's last OVERDUB pass mixed
    std::uint64_t overdubTicket = 0;
    bool overdubBuilding = false;
    int overdubTrack = -1; // the take the OVERDUB being mixed belongs to
    // LIVE ARM sent and not yet echoed by the engine nor shown in its lane: the request's id (1 … 2^24 − 1, exact in
    // the message's float; 0 = none) and scene, per track. The engine echoes the id (the lane's liveArmAck) once it
    // has the arm, also when it refuses it (a take recording there, another input pair in flight) or the take ran
    // between two frames.
    std::array<std::uint32_t, base::kTracks> armIds {};
    std::array<int, base::kTracks> armScenes {};
    std::uint32_t armId = 0; // the last request's id
    std::uint32_t disarmPending = 0; // bit t: track t's LIVE DISARM, not sent yet (a full queue)
    // Each track's input for its live takes (live.source; model/InputCodes.h, 3 = RESAMPLE) and its NUDGE as sent.
    std::array<int, base::kTracks> liveSources {};
    std::array<int, base::kTracks> liveNudges {};
    bool samplingOpen = false, liveOpen = false;
    gui::screens::SamplingView view;
    gui::screens::SamplingSelection selection; // SAMPLING/EDIT's, for (selectionScene, selection.track)
    int selectionScene = -1;
    std::int64_t selectionFrames = 0; // the sample's length it was made on
    const dsp::SampleBuffer* selectionBuffer = nullptr; // … and its audio (compared, never read)
    std::vector<std::string> selectionSamples;          // that sample's id, and those of the edits made from it
    bool selectionTouched = false;                      // START, END, BAR or BPM was set by hand
    double knownBpm = 0; // the sample's own tempo, from its sidecar or set here; 0 = BAR and BPM are a guess
    bool keepSelection = false; // SAMPLING/EDIT was left for SLICE, whose BACK returns to it
    edit::Subscription opened; // the bus: a new project
    edit::ChangeSet exchanged; // the guard's scratch

    engine::bridge::EngineBridge* bridge() const noexcept
    {
        return sh.ctx.engine != nullptr ? &sh.ctx.engine->bridge() : nullptr;
    }
    // False only when the engine's message queue was full and the message is lost (no engine: nothing to send to).
    bool control(ControlId id, float value, bool flag = false, int a = 0, int b = 0) const
    {
        auto* br = bridge();
        return br == nullptr || br->control(id, value, flag, a, b);
    }
    int setting(SamplingSetting s) const noexcept
    {
        return static_cast<int>(std::lround(settings[static_cast<std::size_t>(s)]));
    }
    // LIVE SAMPLING's track (live.track, 0-based): its SOURCE, NUDGE and tools.
    int screenTrack() const noexcept { return setting(gui::screens::kLiveTrack) & (base::kTracks - 1); }
    // A live command's track: a = track + 1, 0 = the newest live take (else the screen's track).
    int targetOf(int a) const noexcept
    {
        return a > 0 ? (a - 1) & (base::kTracks - 1) : (newest >= 0 ? newest : screenTrack());
    }
    // SAMPLING/EDIT's take waits or records: what would start another or change its SOURCE is refused, with a toast.
    bool takeBusy() const
    {
        const auto take = gui::screens::takeInFlight(hub);
        if (take.track != 0)
            sh.toast(gui::screens::takeBusyText(take, sh.scene() + 1).view());
        return take.track != 0;
    }
    // That take has ended and the next frame builds it. A REC now would replace it before it is a file.
    bool takeEnded() const noexcept
    {
        return hub != nullptr &&
               static_cast<cap::RecState>(hub->status.state.load(std::memory_order_acquire)) == cap::RecState::Done &&
               hub->status.takeSeq.load(std::memory_order_relaxed) != builtSeq;
    }
    // The sampler's SOURCE as the engine follows it: LIVE SAMPLING's track's input while it is open, else
    // SAMPLING/EDIT's.
    int currentSource() const noexcept
    {
        return liveOpen ? liveSources[static_cast<std::size_t>(screenTrack())] : setting(gui::screens::kSmpSource);
    }
    // The input monitor. SAMPLING/EDIT plays the input it records (MONITOR LEVEL), so nothing with RESAMPLE or a track;
    // LIVE SAMPLING when INPUT MONITOR says so. Its sound goes into the master, so SAMPLING/EDIT's RESAMPLE take keeps
    // it off to its end, whichever screen is open.
    bool monitorOn() const noexcept
    {
        const int source = setting(gui::screens::kSmpSource);
        if (samplingOpen)
            return ! model::input::internalSource(source);
        return liveOpen && setting(gui::screens::kLiveMonitor) != 0 &&
               (source != model::input::kCodeSpecial || gui::screens::takeInFlight(hub).track == 0);
    }
    const cap::LiveLaneStatus* lane(int track) const noexcept
    {
        return hub != nullptr ? &hub->status.lane(track) : nullptr;
    }
    // Track t's lane: a take armed or recording there (in any scene).
    bool laneBusy(int track) const noexcept
    {
        const auto* l = lane(track);
        if (l == nullptr)
            return false;
        const auto state = static_cast<cap::LiveState>(l->liveState.load(std::memory_order_acquire));
        return state == cap::LiveState::Armed || state == cap::LiveState::Recording;
    }
    // Another track's take is on its way (an arm sent, armed, recording, an OVERDUB) from an input of another pair than
    // `code`'s: tracks record at the same time from one pair (the engine refuses the arm too).
    bool otherPairBusy(int track, int code) const
    {
        const int pair = model::input::pairOf(code);
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (t == track)
                continue;
            const auto i = static_cast<std::size_t>(t);
            int input = -1;
            if (laneBusy(t))
                input = lane(t)->liveInput.load(std::memory_order_relaxed);
            else if (armIds[i] != 0 || overdubActive(t))
                input = liveSources[i];
            if (input >= 0 && model::input::pairOf(input) != pair)
                return true;
        }
        return false;
    }

    // Metering needs the status but no audio history. Allocate the full ring only for recording or RETRO.
    bool ensureHub(bool record)
    {
        if (hub != nullptr && (! record || hub->ring.capacity() > 0))
            return true;
        auto* next = new (std::nothrow) cap::CaptureHub;
        if (next == nullptr || (record && ! next->ring.allocate(static_cast<std::int64_t>(kRingSeconds * base::kEngineRate))))
        {
            delete next;
            sh.toast(record ? "Not enough memory to record" : "Not enough memory for input metering");
            return false;
        }
        next->sampleRate = base::kEngineRate;
        if (hub != nullptr)
        {
            next->status.clips.store(hub->status.clips.load(std::memory_order_relaxed), std::memory_order_relaxed);
            hub->release();
        }
        hub = next;
        installed = false;
        return true;
    }
    // The hub into the engine (once; again after a full queue refused it), then the session values.
    void installHub()
    {
        auto* br = bridge();
        if (hub == nullptr || br == nullptr || installed)
            return;
        hub->retain(); // the engine slot's reference (a full queue gives it back through the destroy function)
        installed = br->installRaw(engine::bridge::InstallKind::CaptureHub, 0, 0, hub, &cap::releaseCaptureHub);
        if (installed)
            pendingSettings.set();
    }
    // A full queue must not let the next REC see the previous project. Retry before arming
    // and on each frame, in FIFO order with the rest of the sampler controls.
    bool resetProjectIfNeeded()
    {
        if (projectResetPending && control(ControlId::SamplingNewProject, 0))
            projectResetPending = false;
        return ! projectResetPending;
    }
    bool ready()
    {
        if (! ensureHub(true))
            return false;
        installHub();
        return (installed || bridge() == nullptr) && flushControls();
    }
    void enableMeter()
    {
        if (ensureHub(false))
            installHub();
    }
    // RETRO takes bars that have already played, so the ring must be filling before REC: with RETRO on and LIVE
    // SAMPLING open the hub is allocated and installed now, not on the first arm.
    void retroRing()
    {
        if (liveOpen && setting(gui::screens::kLiveRetro) != 0)
            ready();
    }

    bool postSetting(SamplingSetting s) const
    {
        const int v = setting(s);
        switch (s)
        {
        case gui::screens::kSmpSource: return control(ControlId::SamplingSource, static_cast<float>(currentSource()));
        case gui::screens::kSmpThreshold: return control(ControlId::SamplingThreshold, static_cast<float>(v));
        case gui::screens::kSmpLength: return control(ControlId::SamplingLength, static_cast<float>(v));
        case gui::screens::kSmpQuantize: return control(ControlId::SamplingQuantize, static_cast<float>(v));
        case gui::screens::kLiveLength:
            return control(ControlId::LiveLength, static_cast<float>(std::clamp(v, 0, base::capture::kLiveTrackCycle)));
        case gui::screens::kLiveStart: return control(ControlId::LiveStart, static_cast<float>(v));
        case gui::screens::kLiveLoopAfterRec: return control(ControlId::LiveLoopAfterRec, 0, v != 0);
        case gui::screens::kLiveNudge: // the screen's track's
            return control(ControlId::LiveNudge, static_cast<float>(v), false, screenTrack());
        case gui::screens::kLiveRetro: return control(ControlId::LiveRetro, 0, v != 0);
        default: return true; // live.track, live.monitor (flushControls' Monitor): the session's own
        }
    }
    void send(SamplingSetting s)
    {
        pendingSettings.set(static_cast<std::size_t>(s), ! postSetting(s));
    }
    // A full bridge may accept the hub but only some of its controls. Retry just the missing values on the
    // message thread, before REC and on each frame. A close must still cancel the old arm on a quick reopen.
    bool flushControls()
    {
        if (! resetProjectIfNeeded())
            return false;
        const auto post = [this](bool& pending, ControlId id, bool on) {
            if (pending)
                pending = ! control(id, 0, on);
            return ! pending;
        };
        for (int t = 0; t < base::kTracks; ++t)
            if (((disarmPending >> t) & 1u) != 0)
            {
                if (! control(ControlId::LiveDisarm, 0, false, t))
                    return false;
                disarmPending &= ~(1u << t);
            }
        const bool monitor = monitorOn();
        monitorPending |= monitor != monitorSent; // the take that kept it off ended
        if (! post(closePending, ControlId::LiveMode, false) ||
            ! post(openPending, ControlId::LiveMode, true) ||
            ! post(screenPending, ControlId::SamplingScreen, samplingOpen) ||
            ! post(monitorPending, ControlId::Monitor, monitor))
            return false;
        monitorSent = monitor;
        if (pendingSettings.any())
            for (std::size_t i = 0; i < pendingSettings.size(); ++i)
                if (pendingSettings[i])
                {
                    if (! postSetting(static_cast<SamplingSetting>(i)))
                        return false;
                    pendingSettings.reset(i);
                }
        return true;
    }

    // ---- takes ----
    Take* takeOf(int scene, int track)
    {
        for (auto& t : takes)
            if (t.scene == scene && t.track == track)
                return &t;
        return nullptr;
    }
    const Take* takeOf(int scene, int track) const
    {
        for (const auto& t : takes)
            if (t.scene == scene && t.track == track)
                return &t;
        return nullptr;
    }
    // The track plays the sample `id`.
    bool plays(int scene, int track, const std::string& id) const
    {
        const auto& tr = sh.project()
                             .scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                             .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
        return tr.playback.sample == id;
    }
    // Some track plays the sample `id`.
    bool playsAnywhere(const std::string& id) const
    {
        for (int scene = 0; scene < base::kScenes; ++scene)
            for (int track = 0; track < base::kTracks; ++track)
                if (plays(scene, track, id))
                    return true;
        return false;
    }
    // Not saved yet: still on its track, or on its way there (its file loading onto the track). A load that another
    // choice of the track superseded never arrives, so that take no longer holds the slot or the project.
    bool unsaved(const Take& t) const { return t.sample.empty() ? loadingOnto(t) : plays(t.scene, t.track, t.sample); }
    bool loadingOnto(const Take& t) const
    {
        if (sh.ctx.samples == nullptr)
            return true;
        auto& tracks = sh.ctx.samples->tracks();
        const base::SceneIndex scene {t.scene};
        const base::TrackIndex track {t.track};
        return tracks.loading(scene, track) && tracks.path(scene, track) == tracks.refFor(t.file, {}).path;
    }
    bool unsavedAt(int scene, int track) const
    {
        const auto* t = takeOf(scene, track);
        return t != nullptr && unsaved(*t);
    }
    // A take is on its way to (scene, track): SAMPLING in standby or recording, a live take armed or recording, an
    // OVERDUB pass until it is mixed, or a finished take not built yet.
    // A project change checks all slots in one pass over the audio thread's finished takes.
    bool pendingAt(int scene, int track) const
    {
        const auto matches = [scene, track](int s, int t) { return scene < 0 || (s == scene && t == track); };
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto i = static_cast<std::size_t>(t);
            if ((overdubActive(t) || overdubEnded(t) || (overdubBuilding && overdubTrack == t)) &&
                matches(liveSlots[i].scene, t))
                return true;
            if (armIds[i] != 0 && matches(armScenes[i], t))
                return true;
            if (laneBusy(t) && matches(lane(t)->liveScene.load(std::memory_order_relaxed), t))
                return true;
        }
        if (hub == nullptr)
            return false;
        const auto& st = hub->status;
        if ((gui::screens::takeInFlight(hub).track != 0 || takeEnded()) &&
            matches(st.takeScene.load(std::memory_order_relaxed), st.takeTrack.load(std::memory_order_relaxed)))
            return true;
        for (const auto& f : finishedLive)
            if (matches(f.scene, f.track))
                return true;
        for (int k = 0; k < cap::kFinishedSlots; ++k) // finished since the last frame, not noted yet
        {
            cap::FinishedTake f;
            if (! readFinishedSlot(st, k, f))
                return true; // being written at this moment, again and again: hold every slot for now
            if (fresh(f.seq) && f.length > 0 && matches(f.scene, f.track))
                return true;
        }
        return false;
    }
    // A finished take's record not noted yet, nor forgotten.
    bool fresh(std::uint32_t seq) const noexcept
    {
        return newer(seq, forgotLiveSeq) && std::find(notedLive.begin(), notedLive.end(), seq) == notedLive.end();
    }
    // A finished-take slot, read again while the audio thread is writing it (a write is a few stores).
    static bool readFinishedSlot(const cap::CaptureStatus& st, int slot, cap::FinishedTake& f) noexcept
    {
        for (int attempt = 0; attempt < 8; ++attempt)
            if (st.readFinished(slot, f))
                return true;
        return false;
    }
    bool protects(int scene, int track) const { return unsavedAt(scene, track) || pendingAt(scene, track); }

    // The bus guard: an edit that replaces a protected slot's track or scene whole is refused (the header).
    bool refuses(const edit::Command& c)
    {
        exchanged.clear();
        edit::collectExchanged(c, exchanged);
        for (const auto& x : exchanged.structural())
        {
            if ((x.kind != edit::Structure::Scene && x.kind != edit::Structure::Track) || ! x.scope.scene.valid())
                continue;
            const int scene = x.scope.scene.value();
            bool hit = false;
            if (x.kind == edit::Structure::Track)
                hit = x.scope.track.valid() && protects(scene, x.scope.track.value());
            else
                for (int t = 0; t < base::kTracks && ! hit; ++t)
                    hit = protects(scene, t);
            if (hit)
            {
                const auto take = gui::screens::takeInFlight(hub);
                const bool coming = take.scene == scene + 1 && (x.kind == edit::Structure::Scene ||
                                                                x.scope.track.value() + 1 == take.track);
                if (! coming || ! takeBusy())
                    sh.toast("Save the take on that track first");
                return true;
            }
        }
        return false;
    }
    // Why the project may not change now ("" = it may): a take on its way, or its file still being read onto its track.
    std::string projectChangeBlocked() const
    {
        const bool landing = std::any_of(takes.begin(), takes.end(), [this](const Take& t) {
            return t.sample.empty() && unsaved(t);
        });
        return landing || pendingAt(-1, -1) ? "A take is armed or recording. Stop or finish it first" : "";
    }
    // Why IMPORT SCENE may not replace `scene` now ("" = it may): the takes the bus guard protects there.
    std::string sceneImportBlocked(int scene) const
    {
        const auto there = " the take in SCENE " + std::to_string(scene + 1) + " first";
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (pendingAt(scene, t))
                return "Stop or finish" + there;
            if (unsavedAt(scene, t))
                return "Save or unload" + there;
        }
        return {};
    }
    bool anyUnsaved() const
    {
        return std::any_of(takes.begin(), takes.end(), [this](const Take& t) { return unsaved(t); });
    }
    // A new project: nothing recorded into the old one belongs to it.
    void projectReplaced()
    {
        selectionScene = -1;
        takes.clear();
        lastNumber.fill(0); // a new project restarts its recording numbers (kept takes on disk are still skipped)
        projectResetPending = installed;
        resetProjectIfNeeded();
        for (int t = 0; t < base::kTracks; ++t)
            forgetLive(t);
        armIds = {};
        finishedLive.clear();
        if (hub != nullptr)
        {
            builtSeq = hub->status.takeSeq.load(std::memory_order_acquire);
            forgotLiveSeq = hub->status.lastLiveSeq.load(std::memory_order_acquire); // running takes too
            notedLive = {};
        }
    }
    void forgetLive(int track)
    {
        if (overdubTrack == track)
        {
            ++overdubTicket;
            overdubBuilding = false;
            overdubTrack = -1;
        }
        liveSlots[static_cast<std::size_t>(track)] = {};
        if (newest == track)
            newest = -1;
    }

    fs::path recordings() const
    {
        if (sh.ctx.samples == nullptr)
            return {};
        return sh.ctx.samples->recordingsDirectory();
    }
    // A recording or an edit makes a file. Where SAVE TO's stick is missing it does not start, and says why.
    bool nowhereToSave() const
    {
        const auto why = sh.ctx.samples != nullptr ? sh.ctx.samples->cannotSave() : std::string();
        if (! why.empty())
            sh.toast(why);
        return ! why.empty();
    }

    // A live take's file, named as the stock unit's LIVE SAMPLING names its takes: bpm<tempo>_<length>_<n>.wav, the
    // tempo rounded to a whole BPM (120.3 → 120, 121.5 → 122), the length Qbeat (1/4 beat), Hbeat (1/2 beat), 1beat …
    // 32beat; a MANUAL take, or one ended early, has no length: bpm<tempo>_<n>.wav. n = the first number from 0 that
    // Recordings/ does not have (every take is written there at once, so the name is the one SAVE keeps). No tempo
    // recorded (0): 120.
    static std::string liveStem(float bpm, float beats)
    {
        char stem[40];
        const long tempo = bpm > 0.0f ? std::lround(std::clamp(static_cast<double>(bpm), 1.0, 999.0)) : 120;
        if (beats == 0.25f)
            std::snprintf(stem, sizeof stem, "bpm%ld_Qbeat_", tempo);
        else if (beats == 0.5f)
            std::snprintf(stem, sizeof stem, "bpm%ld_Hbeat_", tempo);
        else if (beats >= 1.0f)
            std::snprintf(stem, sizeof stem, "bpm%ld_%ldbeat_", tempo, std::lround(static_cast<double>(beats)));
        else
            std::snprintf(stem, sizeof stem, "bpm%ld_", tempo);
        return stem;
    }
    static fs::path liveName(const fs::path& dir, const cap::FinishedTake& take)
    {
        const auto stem = liveStem(take.bpm, take.beats);
        for (int n = 0;; ++n)
        {
            const auto file = dir / (stem + std::to_string(n) + ".wav");
            const auto free = domain::libraryFiles::recordingNameFree(file);
            if (! free)
                return {};
            if (free.value())
                return file;
        }
    }

    // Repeated takes on a slot need only check its last number and newer candidates.
    std::array<int, base::kScenes * base::kTracks> lastNumber {};
    fs::path freeName(const fs::path& dir, int scene, int track)
    {
        auto& number = lastNumber[static_cast<std::size_t>(scene * base::kTracks + track)];
        char name[48];
        for (int n = std::max(1, number);; ++n)
        {
            std::snprintf(name, sizeof name, "REC S%02d T%02d %03d.wav", scene + 1, track + 1, n);
            const auto file = dir / name;
            const auto free = domain::libraryFiles::recordingNameFree(file);
            if (! free)
                return {};
            if (free.value())
            {
                number = n;
                return file;
            }
        }
    }

    // The take's tempo beside its file as a stock sample's ("<file>.dat": SampleAdjunctData bar, bpm, sampleNum), so
    // TIME STRETCH knows the sample's BPM, after a reopen too. False: none written (it would play at an estimate).
    static bool writeTempo(const fs::path& file, double bpm, std::int64_t frames, double rate, bool capture = false)
    {
        if (! (bpm > 0.0) || frames <= 0 || ! (rate > 0.0))
            return false;
        namespace sp = services::interop::sp16;
        sp::Node n;
        n.type = "SampleAdjunctData";
        n.props = {{"bar", sp::Var::ofDouble(static_cast<double>(frames) / rate * bpm / 240.0)},
                   {"bpm", sp::Var::ofDouble(bpm)},
                   {"sampleNum", sp::Var::ofInt64(frames)}};
        const auto bytes = sp::encodeTree(n);
        if (capture) // flush the capture pair on a worker after handing off to the decoder
        {
            const auto path = file.string() + ".dat";
            auto* out = std::fopen(path.c_str(), "wbx");
            if (! out)
                return false;
            const bool written = std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
            if (std::fclose(out) == 0 && written)
                return true;
            std::error_code ec;
            fs::remove(path, ec);
            return false;
        }
        services::store::AtomicWriter staged(file.string() + ".dat");
        return staged.writeFile("tempo.dat", bytes) && staged.commitNewFile("tempo.dat");
    }
    // A take's file and the tempo beside it (writeTempo), gone: no sidecar is left for a later file of that name.
    static void removeTake(const fs::path& file)
    {
        std::error_code ec;
        if (! fs::remove(file, ec))
            return;
        const auto tempo = file.string() + ".dat";
        if (fs::is_regular_file(fs::symlink_status(tempo, ec)))
            fs::remove(tempo, ec);
    }
    // A deleted recording resets its slot's number cache, so the discarded number can be reused (a discarded
    // 001 is 001 again, not 004 for the rest of the session). Message thread only, where the cache lives; the
    // worker-side cleanups above stay bare filesystem deletes (their names are LIVE OVERDUB stems, never REC).
    void rewindNumber(const fs::path& file)
    {
        if (file.parent_path() != recordings())
            return;
        int scene = 0, track = 0;
        if (std::sscanf(file.filename().string().c_str(), "REC S%d T%d ", &scene, &track) != 2 ||
            scene < 1 || scene > base::kScenes || track < 1 || track > base::kTracks)
            return;
        lastNumber[static_cast<std::size_t>((scene - 1) * base::kTracks + (track - 1))] = 0;
    }
    // `frames` frames from `fetch(at, n, l, r)` (false = lost) → a 16-bit WAV of `channels` (1: the left side) at
    // `file`, staged privately and published only if the name is still free.
    template <class Fetch>
    static bool writeWav(const fs::path& file, double rate, int channels, std::int64_t frames, Fetch&& fetch,
                         std::optional<platform::shared::WavSampleFormat> precise = {})
    {
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (ec || file.empty())
            return false;
        // Claim our own scratch path. A previous interrupted take may still have its .part.
        auto part = file;
        part += ".part";
        for (int i = 1;; ++i)
        {
            if (auto* reserved = std::fopen(part.c_str(), "wbx"))
            {
                std::fclose(reserved);
                break;
            }
            if (errno != EEXIST)
                return false;
            part = file.string() + ".part-" + std::to_string(i);
        }
        struct Cleanup
        {
            const fs::path& path;
            ~Cleanup()
            {
                std::error_code ignored;
                fs::remove(path, ignored);
            }
        } cleanup {part};
        platform::shared::WavWriter w;
        if (frames <= 0 || ! w.open(part.string(), static_cast<int>(rate), channels,
                                     precise.value_or(platform::shared::WavSampleFormat::Pcm16)))
            return false;
        std::vector<float> l(kChunk), r(kChunk);
        std::vector<float> exact(precise ? static_cast<std::size_t>(kChunk * channels) : 0);
        std::vector<std::int16_t> out(precise ? 0 : static_cast<std::size_t>(kChunk * channels));
        const auto pcm = [](float x) {
            return static_cast<std::int16_t>(std::lround(std::clamp(x, -1.0f, 1.0f) * 32767.0f));
        };
        bool ok = true;
        for (std::int64_t at = 0; ok && at < frames; at += kChunk)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(kChunk, frames - at));
            ok = fetch(at, n, l.data(), r.data());
            if (precise)
            {
                for (int i = 0; ok && i < n; ++i)
                {
                    exact[static_cast<std::size_t>(i * channels)] = l[static_cast<std::size_t>(i)];
                    if (channels > 1)
                        exact[static_cast<std::size_t>(i * channels + 1)] = r[static_cast<std::size_t>(i)];
                }
                ok = ok && w.write(std::span<const float>(exact.data(), static_cast<std::size_t>(n * channels)));
                continue;
            }
            for (int i = 0; ok && i < n; ++i)
            {
                out[static_cast<std::size_t>(i * channels)] = pcm(l[static_cast<std::size_t>(i)]);
                if (channels > 1)
                    out[static_cast<std::size_t>(i * channels + 1)] = pcm(r[static_cast<std::size_t>(i)]);
            }
            ok = ok && w.write(std::span<const std::int16_t>(out.data(), static_cast<std::size_t>(n * channels)));
        }
        ok = w.close() && ok;
        if (! ok || ! services::store::installNewFile(part, file))
            return false;
        // Overdubs are rendered on workers already. The capture path flushes after decode starts.
        if (precise)
            return base::os::syncFile(file.string()) && base::os::syncDirectory(file.parent_path().string());
        return true;
    }

    // Preserve the exact window and both edit margins, padding unavailable SOURCE history with silence. A mono take
    // (channels 1) is its ring channel `side` (0 left, 1 right: LIVE SAMPLING's ring holds the input's whole pair).
    fs::path writeTake(int scene, int track, std::int64_t from, std::int64_t frames, int channels,
                       const cap::FinishedTake* live = nullptr, int side = 0)
    {
        if (frames <= 0)
            return {};
        for (const auto& place : takePlaces())
        {
            const auto file = place.write([&](const fs::path& dir) {
                using Made = base::Result<fs::path>;
                auto made = writeTakeIn(dir, scene, track, from, frames, channels, live, side);
                return made.empty() ? Made::failure("The recording could not be saved") : Made(std::move(made));
            });
            if (! file)
                continue;
            if (file->parent_path() != recordings())
            {
                keptInside = file.value();
                sh.toast(noStick() + ": the take is on INTERNAL");
            }
            return file.value();
        }
        return {};
    }

    // Where a take goes: SAVE TO's place, then the internal storage when DriftOS was started there, so that a stick that
    // went out since the recording started, or is full, does not cost the take.
    std::vector<SaveFolder> takePlaces() const
    {
        std::vector<SaveFolder> places;
        if (sh.ctx.samples == nullptr)
            return places;
        auto& samples = *sh.ctx.samples;
        const bool ready = samples.cannotSave().empty();
        const auto dir = recordings();
        if (ready && ! dir.empty())
            places.push_back(samples.folder(dir));
        if (const auto inside = samples.recordingsInside(); ! inside.empty() && inside != dir)
            places.push_back(samples.folder(inside));
        return places;
    }
    fs::path keptInside; // the last take that is on the internal storage for want of a stick
    std::string noStick() const
    {
        const auto why = sh.ctx.samples->cannotSave();
        return why.empty() ? "The USB stick could not be written" : why == SavePlace::kNoStick ? "No USB stick" : why;
    }

    fs::path writeTakeIn(const fs::path& dir, int scene, int track, std::int64_t from, std::int64_t frames, int channels,
                         const cap::FinishedTake* live, int side)
    {
        std::error_code ec;
        fs::create_directories(dir, ec);
        const auto file = live != nullptr ? liveName(dir, *live) : freeName(dir, scene, track);
        if (file.empty())
            return {};
        const auto first = live != nullptr ? live->sourceStart : from;
        const auto last = live != nullptr ? hub->status.validUntil(*live) : from + frames;
        const bool ok = writeWav(file, hub->sampleRate, channels, frames, [&](std::int64_t at, int n, float* l, float* r) {
            const auto pos = from + at;
            const int begin = static_cast<int>(std::clamp<std::int64_t>(first - pos, 0, n));
            const int end = static_cast<int>(std::clamp<std::int64_t>(last - pos, begin, n));
            for (auto* channel : {l, r})
            {
                std::fill_n(channel, begin, 0.0f);
                std::fill(channel + end, channel + n, 0.0f);
            }
            if (begin != end && ! hub->ring.read(pos + begin, end - begin, l + begin, r + begin))
                return false;
            if (channels == 1 && side == 1)
                std::copy(r + begin, r + end, l + begin);
            return true;
        });
        if (ok && live != nullptr && ! writeTempo(file, static_cast<double>(live->bpm), frames, hub->sampleRate, true))
            sh.toast("Take recorded without tempo data");
        return ok ? file : fs::path {};
    }

    static model::playback::RegionFrames liveRegion(std::int64_t margin, std::int64_t length, int nudge)
    {
        const auto start = margin + std::clamp<std::int64_t>(nudge, -margin, margin);
        return {start, start, length};
    }

    // The track's lane still holds its slot's take (no newer arm or take there): its NUDGE is the slot's.
    bool ownsLiveWindow(int track) const
    {
        const auto* l = lane(track);
        if (l == nullptr || armIds[static_cast<std::size_t>(track)] != 0 ||
            l->liveSeq.load() != liveSlots[static_cast<std::size_t>(track)].seq)
            return false;
        const auto state = static_cast<cap::LiveState>(l->liveState.load());
        return state != cap::LiveState::Armed && state != cap::LiveState::Recording;
    }

    // NUDGE of track t's take (and its next one). A live loop uses note locks, but pads and a reopened project use the
    // track's stored playback region.
    void nudgeLive(int track, int nudge, edit::Coalesce coalesce)
    {
        const auto i = static_cast<std::size_t>(track);
        const auto& slot = liveSlots[i];
        const bool onLiveTake = slot.scene >= 0 && ! slot.sample.empty() && ownsLiveWindow(track) &&
                                plays(slot.scene, track, slot.sample);
        if (onLiveTake)
            nudge = static_cast<int>(std::clamp<std::int64_t>(nudge, -slot.margin, slot.margin));
        liveNudges[i] = nudge;
        if (track == screenTrack())
        {
            settings[gui::screens::kLiveNudge] = static_cast<float>(nudge);
            send(gui::screens::kLiveNudge);
        }
        else
            control(ControlId::LiveNudge, static_cast<float>(nudge), false, track);
        if (! onLiveTake)
            return;
        const auto r = liveRegion(slot.margin, slot.length, nudge);
        const auto& p = sh.project().scenes[static_cast<std::size_t>(slot.scene)]
                            .tracks[static_cast<std::size_t>(track)].playback;
        if (p.start == r.start && p.loopStart == r.loopStart && p.length == r.length)
            return;
        const auto scope = base::Scope::ofTrack(base::SceneIndex {slot.scene}, base::TrackIndex {track});
        auto group = std::make_unique<edit::CommandGroup>("NUDGE LIVE TAKE", coalesce);
        using Id = params::ParamId;
        group->add(std::make_unique<edit::SetParam>(Id::PlaybackStart, scope, static_cast<double>(r.start)));
        group->add(std::make_unique<edit::SetParam>(Id::PlaybackLoopStart, scope, static_cast<double>(r.loopStart)));
        group->add(std::make_unique<edit::SetParam>(Id::PlaybackLength, scope, static_cast<double>(r.length)));
        sh.bus().execute(std::move(group));
    }

    // A written take onto its track (decode on the workers, then the model edit). live: tell the LiveSampler.
    void loadTake(int scene, int track, const fs::path& file, const cap::FinishedTake* live = nullptr)
    {
        if (sh.ctx.samples == nullptr)
            return;
        Take t;
        t.scene = scene;
        t.track = track;
        t.file = file;
        t.snapshot = snapshotSerial();
        t.rememberFile();
        t.live = live != nullptr;
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        if (const auto* old = takeOf(scene, track)) // a take over an unsaved take: DISCARD goes back to before both
        {
            t.playback = old->playback;
            t.slices = old->slices;
        }
        else
        {
            t.playback = tr.playback;
            t.slices = tr.slices;
        }
        std::erase_if(takes, [&](const Take& o) { return o.scene == scene && o.track == track; });
        if (live != nullptr)
        {
            auto& slot = liveSlots[static_cast<std::size_t>(track)];
            slot.versions.clear();
            slot.layers.clear();
            slot.refreshLoop = false;
            slot.playback = t.playback;
            slot.slices = t.slices;
        }
        takes.push_back(t);
        // Copy the take's own selection into the async request. Another take may finish before decoding does.
        assignFile(scene, track, file, true, false, live != nullptr ? std::optional {*live} : std::nullopt);
        // Closing a WAV makes it readable immediately. Large media flushes must not stall taps or the next take.
        auto written = std::make_shared<bool>(true);
        sh.ctx.samples->workers().run([file, written] {
            std::error_code ec;
            const auto flush = [&](const fs::path& path) {
                if (base::os::syncFile(path.string()))
                    return true;
                if (fs::exists(path, ec))
                    APP_LOG_WARN("sampling", "Could not sync %s", path.c_str());
                return false;
            };
            *written = flush(file);
            flush(file.string() + ".dat"); // not every take has one
            if (! base::os::syncDirectory(file.parent_path().string()))
            {
                *written = false;
                APP_LOG_WARN("sampling", "Could not sync the recordings folder");
            }
        }, [weak = weak_from_this(), file, written] {
            const auto part = weak.lock();
            if (part && ! *written && std::ranges::find(part->takes, file, &Take::file) != part->takes.end())
                part->sh.toast(file.filename().string() + kNotWritten);
        });
    }

    // The stick went out before a take was on it: the sound is still on its track, and EDIT writes it again.
    static constexpr const char* kNotWritten = " is not on the disk. SAVE it in EDIT to keep it";
    bool onDisk(const fs::path& take) const // else says so
    {
        std::error_code ec;
        if (fs::is_regular_file(take, ec))
            return true;
        sh.toast(take.filename().string() + kNotWritten);
        return false;
    }

    // ---- SAMPLING/EDIT's selection ----
    // The selection of (scene, track): the whole sample when it was another slot's or another sound's. An edit that keeps
    // the length (NORMALIZE, a fade) and its UNDO keep the selection, so the next edit acts on the same stretch.
    const gui::screens::SamplingSelection& selected(int scene, int track)
    {
        const auto* b = sh.ctx.samples != nullptr
                            ? sh.ctx.samples->tracks().current(base::SceneIndex {scene}, base::TrackIndex {track})
                            : nullptr;
        if (b == nullptr || b->frames <= 0) // nothing to select there: another track's selection stays
        {
            static const gui::screens::SamplingSelection none;
            return none;
        }
        const auto& playback = sh.project().scenes[static_cast<std::size_t>(scene)]
                                   .tracks[static_cast<std::size_t>(track)].playback;
        const auto& id = playback.sample;
        const bool family = std::find(selectionSamples.begin(), selectionSamples.end(), id) != selectionSamples.end();
        const bool same = selectionScene == scene && selection.track == track && selectionFrames == b->frames &&
                          family && (selectionTouched || selectionBuffer == b);
        // Undo, redo and AUTO change the track tempo without changing its buffer or selection.
        if (same && selection.sourceBpm == playback.sourceBpm)
            return selection;
        if (! same)
        {
            selectionScene = scene;
            selectionFrames = b->frames;
            selectionBuffer = b;
            selectionSamples = {id};
            selectionTouched = false;
            selection = {track, 0, b->frames};
        }
        // Sidecar bars describe the whole file even when AUTO is pressed with a shorter range selected.
        const auto tag = sh.ctx.samples->tracks().tempo(base::SceneIndex {scene}, base::TrackIndex {track});
        const auto tempo = engine::voice::stretch::sampleTempo(playback.sourceBpm > 0 ? playback.sourceBpm : tag.bpm,
                                                               tag.bars, static_cast<double>(b->frames) / b->sampleRate,
                                                               sh.project().settings.tempo);
        knownBpm = tempo.estimated ? 0.0 : tempo.bpm;
        selection = {track, selection.start, selection.end, tempo.bars, tempo.bpm, knownBpm > 0, knownBpm > 0,
                     playback.sourceBpm};
        if (same)
            followLength();
        return selection;
    }
    double selectedSeconds() const
    {
        const auto* b = sh.ctx.samples->tracks().current(base::SceneIndex {selectionScene}, base::TrackIndex {selection.track});
        return b != nullptr ? static_cast<double>(selection.end - selection.start) / b->sampleRate : 0.0;
    }
    void followLength() // BAR × 4 beats = BPM × the selection's length
    {
        const double seconds = selectedSeconds();
        if (seconds <= 0)
            return;
        if (selection.holdBpm)
            selection.bars = selection.bpm * seconds / 240.0;
        else
            selection.bpm = selection.bars * 240.0 / seconds;
    }
    // An edit of the selected sample that keeps its length is about to replace it with sample `id`.
    void editedInto(int scene, int track, const std::string& id)
    {
        if (selectionScene == scene && selection.track == track)
            selectionSamples.push_back(id);
    }
    bool select(int track, std::int64_t start, std::int64_t end)
    {
        track &= base::kTracks - 1;
        if (selected(sh.scene(), track).track != track || start < 0 || end <= start || end > selectionFrames)
            return false;
        selection.start = start;
        selection.end = end;
        selectionTouched = true;
        followLength();
        return true;
    }
    bool setTempo(int track, double value, bool bpm)
    {
        const int scene = sh.scene();
        if (track < 0 || track >= base::kTracks || selected(scene, track).track != track ||
            sh.ctx.samples->tracks().loading(base::SceneIndex {scene}, base::TrackIndex {track}) || value <= 0)
            return false;
        const double seconds = selectedSeconds();
        if (! (seconds > 0))
            return false;
        const double source = bpm ? value : value * 240.0 / seconds;
        if (source < 20.0 || source > 300.0)
        {
            sh.toast("Source tempo must be 20 to 300 BPM");
            return false;
        }
        if (! domain::setSampleBpm(sh.bus(), scene, track, source) && selection.sourceBpm != source)
            return false;
        selection.holdBpm = bpm;
        selection.bars = source * seconds / 240.0;
        selection.bpm = selection.sourceBpm = knownBpm = source;
        selection.known = selectionTouched = true;
        return true;
    }
    // PAD PLAYS SELECTION: the track's PLAYBACK start and length become the selection's.
    bool usePlayback(int scene, int track)
    {
        scene &= base::kScenes - 1;
        track &= base::kTracks - 1;
        const auto& s = selected(scene, track);
        if (s.track != track)
            return false;
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        auto next = tr.playback;
        next.start = next.loopStart = s.start;
        next.length = s.end - s.start;
        if (next == tr.playback)
        {
            sh.toast("Pad " + std::to_string(track + 1) + " plays this selection already");
            return false;
        }
        sh.bus().history().seal();
        const bool ok = domain::restoreSample(sh.bus(), scene, track, next, tr.slices, "PAD PLAYS SELECTION");
        sh.bus().history().seal();
        if (ok)
            sh.toast("Pad " + std::to_string(track + 1) + " plays the selection");
        return ok;
    }

    // SAMPLING/EDIT's take is on its track: said where the user does not see it.
    void sayLanded(int scene, int track, const fs::path& file) const
    {
        const bool here = scene == sh.scene();
        if (samplingOpen && here && track == sh.track())
            return;
        sh.toast("Take finished on " + (here ? std::string() : "scene " + std::to_string(scene + 1) + " ") + "track " +
                 std::to_string(track + 1) + (file == keptInside ? ". " + noStick() + ": it is on INTERNAL" : ""));
    }

    // A file onto a track: decode on the workers, then the model edit (one undo step). live: the LiveSampler hears
    // that take `seq` is in the slot.
    void assignFile(int scene, int track, const fs::path& file, bool resetSlices, bool keepRegion,
                    std::optional<cap::FinishedTake> live = {})
    {
        std::weak_ptr<SamplingPart> self = weak_from_this();
        sh.ctx.samples->tracks().loadFile(
            base::SceneIndex {scene}, base::TrackIndex {track}, file, base::kEngineRate,
            [self, resetSlices, keepRegion, live, file, generation = sh.bus().generation()](
                base::SceneIndex s, base::TrackIndex tr2, base::Result<lib::SampleHandle> r, const lib::LoadInfo& info) {
                auto part = self.lock();
                if (! part || part->sh.bus().generation() != generation)
                    return;
                auto* take = part->takeOf(s.value(), tr2.value());
                if (take != nullptr && take->file != file)
                    take = nullptr; // a later take of the slot
                auto& slot = part->liveSlots[static_cast<std::size_t>(tr2.value())];
                const bool ours = live && slot.seq == live->seq && slot.scene == s.value();
                if (live && ! ours && take == nullptr)
                    return; // unloaded, superseded or from a previous project
                if (! r)
                {
                    part->sh.toast("Recording could not be loaded");
                    if (take != nullptr) // never on its track: nothing to save or discard
                        std::erase_if(part->takes, [&](const Take& o) {
                            return o.scene == s.value() && o.track == tr2.value() && o.file == file;
                        });
                    if (ours)
                        part->forgetLive(tr2.value());
                    return;
                }
                domain::SampleLoad load;
                load.ref = part->sh.ctx.samples->tracks().refFor(info.file, info, &part->sh.project());
                load.frames = r.value() ? r.value()->frames : 0;
                load.resetSlices = resetSlices;
                load.keepRegion = keepRegion;
                if (live)
                {
                    const auto nudge = ours && part->ownsLiveWindow(tr2.value())
                                           ? part->liveNudges[static_cast<std::size_t>(tr2.value())]
                                           : live->nudge;
                    load.region = liveRegion(live->margin, live->length, nudge);
                    // A looped sample on its track (LOOP AFTER REC, pads, steps), with TIME STRETCH on: the track's
                    // own, else MASTER TEMPO. It plays as recorded at the take's tempo and stretched at another. Only
                    // with the take's tempo read back from its sidecar: without it TIME STRETCH would guess the tempo
                    // from the file's length (its margins too) and play it at the wrong speed, so then OFF.
                    const auto& now = part->sh.project().scenes[static_cast<std::size_t>(s.value())]
                                          .tracks[static_cast<std::size_t>(tr2.value())].playback;
                    load.loop = true;
                    using model::StretchMode;
                    load.stretch = ! (info.sidecarBpm > 0.0) ? StretchMode::Off
                                   : now.stretch != StretchMode::Off ? now.stretch
                                                                     : StretchMode::MasterTempo;
                }
                if (keepRegion)
                    part->editedInto(s.value(), tr2.value(), load.ref.id);
                else if (part->selectionScene == s.value() && part->selection.track == tr2.value())
                    part->selectionScene = -1; // another sound: its selection is all of it
                domain::assignSample(part->sh.bus(), s.value(), tr2.value(), load);
                if (take != nullptr)
                {
                    take->sample = load.ref.id;
                    if (! live)
                        part->sayLanded(s.value(), tr2.value(), file);
                }
                if (ours)
                {
                    slot.sample = load.ref.id;
                    slot.versions.push_back({load.ref.id, file});
                    part->control(ControlId::LiveTakeReady, static_cast<float>(live->seq), false, tr2.value());
                }
            });
    }

    // ---- EDIT (SMP-009, UID-780/781): the edits act on SAMPLING/EDIT's selection.
    static std::string safeName(std::string_view name)
    {
        std::string out;
        for (const char c : name)
            out.push_back(c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 ? '_' : c);
        while (! out.empty() && (out.back() == ' ' || out.back() == '.'))
            out.pop_back();
        return out;
    }

    // Explicit SAVE CHANGES goes alongside stock saves. Temporary recordings and edit history stay separate.
    fs::path savedSelections() const
    {
        if (sh.ctx.samples == nullptr || sh.ctx.document == nullptr)
            return recordings();
        const auto base = sh.ctx.samples->samplesDirectory();
        if (base.empty())
            return {};
        const auto project = safeName(sh.ctx.document->name());
        return base / "Saved" / (project.empty() ? "Untitled" : project);
    }

    std::string proposedName;
    const std::string* recordingName()
    {
        const auto* take = takeOf(sh.scene(), sh.track());
        if (take == nullptr || ! unsaved(*take))
            return nullptr;
        proposedName = take->file.stem().string();
        return &proposedName;
    }

    const std::string* selectionName()
    {
        const auto folder = savedSelections();
        if (folder.empty())
            return nullptr;
        std::error_code ec;
        int next = 0;
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto name = it->path().stem().string();
            if (name.size() != 8 || ! name.starts_with("RE") || name.find_first_not_of("0123456789", 2) != std::string::npos)
                continue;
            int number = 0;
            for (std::size_t i = 2; i < name.size(); ++i)
                number = number * 10 + (name[i] - '0');
            next = std::max(next, number + 1);
        }
        char name[24];
        std::snprintf(name, sizeof name, "RE%06d", next);
        proposedName = name;
        return &proposedName;
    }

    static fs::path freeFile(const fs::path& dir, const std::string& stem)
    {
        for (int n = 1;; ++n)
        {
            const auto f = dir / (stem + (n == 1 ? "" : " " + std::to_string(n)) + ".wav");
            const auto free = domain::libraryFiles::recordingNameFree(f);
            if (! free)
                return {};
            if (free.value())
                return f;
        }
    }

    struct EditJob
    {
        SampleRender render;
        int scene, track;
        std::uint64_t generation;
        model::Playback playback;
        fs::path dir;
        bool replace = true;
        bool saveRecording = false;
        std::string editName; // The chosen name stays on the pad even when the WAV needs a collision suffix.
        double bpm = 0;
        std::int64_t selectionStart = 0, selectionEnd = 0;
        chop::Progress progress {};
        gui::Progress* popup = nullptr;
        base::Result<fs::path> result = base::Result<fs::path>::failure("Could not save the sample");

        EditJob(SampleRender r, int s, int t, std::uint64_t g, const model::Playback& p, const fs::path& d)
            : render(std::move(r)), scene(s), track(t), generation(g), playback(p), dir(d) {}
    };
    using Job = std::shared_ptr<EditJob>;
    Job activeEdit;

    void kept(int scene, int track, const std::string& id)
    {
        std::erase_if(takes, [&](const Take& t) { return t.scene == scene && t.track == track && t.sample == id; });
        auto& slot = liveSlots[static_cast<std::size_t>(track)];
        if (slot.scene == scene && slot.sample == id)
            slot.unsaved = false;
    }

    // FILES, BROWSE and both recording screens share the same move. Explicitly naming or moving
    // a recording keeps it. No later DISCARD may delete the new file or a reuse of the old name.
    void moved(const fs::path& from, const fs::path& to)
    {
        if (from.parent_path() == recordings())
            lastNumber.fill(0);
        for (auto& slot : liveSlots)
            for (auto& version : slot.versions)
                if (version.file == from)
                {
                    version.file = to;
                    if (version.sample == slot.sample)
                        slot.unsaved = false;
                }
        std::erase_if(takes, [&](const Take& take) { return take.file == from; });
    }

    bool nameTake(int scene, int track, bool live)
    {
        const auto* take = takeOf(scene, track);
        const auto& slot = liveSlots[static_cast<std::size_t>(track)];
        const auto* id = live ? &slot.sample : (take != nullptr ? &take->sample : nullptr);
        const auto* ref = id == nullptr || id->empty() || (live && slot.scene != scene) ? nullptr : sh.project().sample(*id);
        if (! ref || ! sh.ctx.samples || ! sh.ctx.nameSample || ! plays(scene, track, *id) ||
            pendingAt(scene, track) || editing || normalizing || namingLive || overdubBuilding || overdubbing() >= 0)
        {
            sh.toast("Wait for the recording to finish");
            return false;
        }
        const auto& roots = sh.ctx.samples->tracks().roots();
        const auto* before = live ? nullptr : sh.bus().adoptedFrom(*ref); // a SAVE has copied the take: its own file is named
        const auto file = lib::resolveSamplePath(before != nullptr ? *before : ref->path, roots);
        if (! file || (! live && take->file != *file) || ! onDisk(*file))
        {
            sh.toast("The recording's file was not found");
            return false;
        }
        const auto weak = weak_from_this();
        auto current = [weak, scene, track, id = *id, live, generation = sh.bus().generation(), path = ref->path] {
            auto owner = weak.lock();
            if (! owner || owner->sh.bus().generation() != generation || ! owner->plays(scene, track, id) ||
                owner->pendingAt(scene, track) || owner->editing || owner->normalizing ||
                owner->overdubBuilding || owner->overdubbing() >= 0)
                return false;
            const auto* sample = owner->sh.project().sample(id);
            if (! sample || sample->path != path)
                return false;
            if (live)
            {
                const auto& candidate = owner->liveSlots[static_cast<std::size_t>(track)];
                return candidate.scene == scene && candidate.sample == id;
            }
            const auto* candidate = owner->takeOf(scene, track);
            return candidate && candidate->sample == id;
        };
        return sh.ctx.nameSample({*file, ! live, current, [weak, scene, track, id = *id] {
            if (auto owner = weak.lock())
                owner->kept(scene, track, id);
        }});
    }

    // Track t's live take can be normalized, overdubbed, its layer undone (the view's masks).
    bool canNormalize(int t) const
    {
        const auto& slot = liveSlots[static_cast<std::size_t>(t)];
        return slot.scene >= 0 && ! slot.sample.empty() && ! namingLive && ! editing && ! normalizing &&
               ! overdubBuilding && overdubbing() < 0;
    }

    bool normalizeLive(int t, std::string name = {})
    {
        const auto& slot = liveSlots[static_cast<std::size_t>(t)];
        if (! canNormalize(t) || sh.ctx.samples == nullptr || ! plays(slot.scene, t, slot.sample))
            return false;

        const base::SceneIndex scene {slot.scene};
        const base::TrackIndex track {t};
        auto& samples = *sh.ctx.samples;
        if (nowhereToSave())
            return false;
        auto buffer = lib::SampleHandle::retain(samples.tracks().current(scene, track));
        const auto dir = recordings();
        if (! buffer || dir.empty() || slot.length <= 0 || samples.tracks().loading(scene, track))
            return false;
        const auto nudge = std::clamp<std::int64_t>(liveNudges[static_cast<std::size_t>(t)], -slot.margin, slot.margin);
        const auto start = std::min(slot.margin + nudge, buffer->frames);
        const auto end = start + std::min(slot.length, buffer->frames - start);
        const auto original = slot.sample;
        const auto* ref = sh.project().sample(original);
        if (name.empty())
        {
            auto request = gui::popups::sampleName("NORMALIZE TAKE", (ref ? ref->name : std::string("TAKE")) + " NORM");
            if (sh.ctx.host)
            {
                namingLive = true;
                request.onResult = [weak = weak_from_this(), scene, track, original, generation = sh.bus().generation()]
                                   (int button, std::string_view stem) {
                    const auto owner = weak.lock();
                    if (! owner)
                        return;
                    owner->namingLive = false;
                    const auto& current = owner->liveSlots[static_cast<std::size_t>(track.value())];
                    if (button == 1 && (owner->sh.bus().generation() != generation || current.scene != scene.value() ||
                        current.sample != original || ! owner->normalizeLive(track.value(), std::string(stem))))
                        owner->sh.toast("Cannot normalize this take");
                };
                sh.ctx.host->showDialog(std::move(request));
                return true;
            }
            name = request.text;
        }
        const auto& playback = sh.project().scenes[static_cast<std::size_t>(slot.scene)]
                                    .tracks[static_cast<std::size_t>(t)].playback;
        auto job = std::make_shared<EditJob>(SampleRender {Edit::NormalizeTake, buffer, start, end - start},
                                             slot.scene, t, sh.bus().generation(), playback, dir);
        job->bpm = slot.bpm;
        return startEdit(job, std::move(name));
    }

    void loadLiveEdit(const Job& job)
    {
        const auto scene = base::SceneIndex {job->scene};
        const auto track = base::TrackIndex {job->track};
        const auto original = job->playback.sample;
        const auto file = job->result.value();
        sh.ctx.samples->pool().request(
            {file, base::kEngineRate, true},
            [weak = weak_from_this(), job, file, scene, track, original](base::Result<lib::SampleHandle> loaded, const lib::LoadInfo& info) {
                const auto owner = weak.lock();
                if (! owner || owner->activeEdit != job)
                    return;
                owner->activeEdit.reset();
                owner->editing = owner->normalizing = false;
                auto& slot = owner->liveSlots[static_cast<std::size_t>(track.value())];
                if (loaded && owner->current(*job) && slot.scene == scene.value() && slot.sample == original)
                {
                    auto& tracks = owner->sh.ctx.samples->tracks();
                    domain::SampleLoad load;
                    load.ref = tracks.refFor(file, info, &owner->sh.project());
                    load.frames = loaded.value()->frames;
                    load.resetSlices = false;
                    load.keepRegion = true;
                    if (domain::assignSample(owner->sh.bus(), scene.value(), track.value(), load))
                    {
                        tracks.sync(owner->sh.project(), scene, track, base::kEngineRate);
                        auto version = owner->liveVersion(track.value(), load.ref.id);
                        if (version == slot.versions.end())
                        {
                            slot.versions.push_back({load.ref.id, file});
                            version = std::prev(slot.versions.end());
                        }
                        else
                        {
                            // A repeated edit after Undo can produce the same version again.
                            removeTake(file);
                        }
                        owner->selectLiveVersion(track.value(), *version);
                        owner->sh.toast("Take normalized");
                        return;
                    }
                }
                removeTake(file);
                if (! loaded)
                    owner->sh.toast("The normalized take could not be loaded");
            });
    }

    bool saveRecording(int scene, int track, std::string_view name, bool replace)
    {
        scene &= base::kScenes - 1;
        track &= base::kTracks - 1;
        const auto* take = takeOf(scene, track);
        if (sh.ctx.samples == nullptr || take == nullptr || ! unsaved(*take) || editing || namingLive || pendingAt(scene, track) ||
            ! gui::popups::sampleNameError(name).empty())
            return false;
        if (std::error_code ec; take->file.stem().string() == name && fs::is_regular_file(take->file, ec)) // else written again
            return keep(scene, track);

        const base::SceneIndex s {scene};
        const base::TrackIndex t {track};
        auto& tracks = sh.ctx.samples->tracks();
        auto buffer = lib::SampleHandle::retain(tracks.current(s, t));
        if (! buffer || tracks.loading(s, t))
            return false;
        auto dir = take->file.parent_path();
        if (! sh.ctx.samples->folder(dir).problem().empty()) // the take's stick is out
        {
            if (nowhereToSave())
                return false;
            dir = recordings();
        }
        const auto& playback = sh.project().scenes[static_cast<std::size_t>(scene)]
                                   .tracks[static_cast<std::size_t>(track)].playback;
        auto job = std::make_shared<EditJob>(SampleRender {Edit::Save, buffer, 0, buffer->frames},
                                             scene, track, sh.bus().generation(), playback, dir);
        job->saveRecording = true;
        job->replace = replace;
        job->bpm = playback.sourceBpm > 0 ? playback.sourceBpm : tracks.tempo(s, t).bpm;
        return startEdit(job, std::string(name));
    }

    bool edit(int scene, int track, Edit op, std::string_view name = {}, bool replace = false)
    {
        if (editing || normalizing || namingLive)
        {
            sh.toast("The last edit is still being written");
            return false;
        }
        scene &= base::kScenes - 1;
        track &= base::kTracks - 1;
        if (sh.ctx.samples != nullptr && sh.ctx.samples->tracks().loading(base::SceneIndex {scene}, base::TrackIndex {track}))
        {
            sh.toast("The last edit is still loading"); // this one would start from the audio before it
            return false;
        }
        const auto* b = sh.ctx.samples != nullptr
                            ? sh.ctx.samples->tracks().current(base::SceneIndex {scene}, base::TrackIndex {track})
                            : nullptr;
        if (b == nullptr || b->frames <= 0)
        {
            sh.toast("No sample on this track");
            return false;
        }
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto chosen = selected(scene, track);
        const std::int64_t start = op == Edit::NormalizeWhole ? 0 : chosen.start;
        const std::int64_t length = op == Edit::NormalizeWhole ? b->frames : chosen.end - chosen.start;
        if (op == Edit::ZeroSnap)
        {
            const int window = domain::slice::windowFrames(*b, base::zero::kNearMs);
            const auto snap = [&](std::int64_t at) {
                return at > 0 && at < b->frames ? domain::slice::nearestZeroCrossing(*b, at, window) : at;
            };
            const auto first = snap(start), end = snap(start + length);
            const bool moved = end > first && (first != start || end != start + length);
            sh.toast(moved ? "The selection is on zero crossings" : "No nearer zero crossings for the selection");
            return moved && select(track, first, end);
        }
        if (op == Edit::Trim && start == 0 && length == b->frames)
        {
            sh.toast("The selection already covers the whole sample");
            return false;
        }
        if (pendingAt(scene, track) || (op == Edit::Paul && protects(scene, track)))
        {
            sh.toast("Save or finish the take on that track first");
            return false;
        }
        if (nowhereToSave())
            return false;
        const auto dir = op == Edit::Save ? savedSelections() : recordings();
        if (dir.empty())
        {
            sh.toast("There is no folder to save it in");
            return false;
        }
        auto job = std::make_shared<EditJob>(SampleRender {op, lib::SampleHandle::retain(b), start, length},
                                             scene, track, sh.bus().generation(), tr.playback, dir);
        job->selectionStart = chosen.start;
        job->selectionEnd = chosen.end;
        // Changing the selection after setting BAR does not retime the source.
        job->bpm = knownBpm;
        if (op == Edit::AutoTrim)
        {
            if (! sh.ctx.host)
                return false;
            static constexpr gui::ColumnSpec threshold {.label = "THRESHOLD (dB)", .kind = gui::ColumnSpec::Kind::Integer,
                .minValue = -90, .maxValue = -12};
            gui::SettingRequest request;
            request.title = "AUTO TRIM";
            request.rows = {{threshold.label, {}, 0, &threshold, -48.0f},
                            {"SCAN", {}, 0, nullptr, 0, false, true, true}};
            request.onCommit = [weak = weak_from_this(), job, db = -48](int row, int, float value) mutable {
                if (row == 0)
                    db = static_cast<int>(value);
                else if (const auto part = weak.lock(); part && ! part->editing && part->current(*job))
                    part->autoTrim(job, db);
            };
            sh.ctx.host->showSetting(std::move(request));
            return true;
        }
        if (op == Edit::Save)
        {
            job->replace = replace;
            return startEdit(job, std::string(name));
        }
        if (op != Edit::Paul)
            return nameEdit(job);
        if (! sh.ctx.host)
            return false;
        static constexpr gui::ColumnSpec ratio {.label = "STRETCH (x)", .kind = gui::ColumnSpec::Kind::Continuous,
            .minValue = 1, .maxValue = 16, .coarseStep = 0.5f, .fineStep = 0.01f};
        gui::SettingRequest request;
        request.title = "PAUL STRETCH";
        request.rows = {{ratio.label, {}, 0, &ratio, 8},
                        {"WINDOW", {"4096 (93 ms)", "8192 (186 ms)", "16384 (372 ms)"}, 1},
                        {"NORMALIZE", {"OFF", "ON"}, 1},
                        {"RENDER", {}, 0, nullptr, 0, false, true, true}};
        request.onCommit = [weak = weak_from_this(), job](int row, int choice, float value) {
            if (row == 0)
                job->render.paul.ratio = std::round(static_cast<double>(value) * 100.0) / 100.0;
            else if (row == 1)
                job->render.paul.window = 4096 << std::clamp(choice, 0, 2);
            else if (row == 2)
                job->render.normalize = choice != 0;
            else if (const auto part = weak.lock(); row == 3 && part)
                part->confirmStretch(job);
        };
        sh.ctx.host->showSetting(std::move(request));
        return true;
    }

    bool current(const EditJob& job) const
    {
        const base::SceneIndex scene {job.scene};
        const base::TrackIndex track {job.track};
        if (job.selectionEnd > 0 && job.render.op != Edit::NormalizeWhole &&
            selectionScene == job.scene && selection.track == job.track &&
            (selection.start != job.selectionStart || selection.end != job.selectionEnd))
            return false;
        return canApplyFileEdit(job.scene, job.track, job.generation, job.playback) &&
               ! sh.ctx.samples->tracks().loading(scene, track) &&
               sh.ctx.samples->tracks().current(scene, track) == job.render.sample.get() &&
               ! pendingAt(job.scene, job.track) && (job.render.op != Edit::Paul || ! protects(job.scene, job.track));
    }

    bool hasRoom(const SampleRender& render)
    {
        const auto available = sh.ctx.samples->pool().availableBytes();
        if (render.fits(available))
            return true;
        if (! render.wavBytes())
            sh.toast("Stretch exceeds the WAV size limit");
        else
        {
            const auto bytes = render.memoryBytes();
            char reason[120];
            std::snprintf(reason, sizeof reason, "Stretch needs %.1f MiB, %.1f MiB available. Reduce STRETCH.",
                          static_cast<double>(bytes) / 1048576.0, static_cast<double>(available) / 1048576.0);
            sh.toast(reason);
        }
        return false;
    }

    void confirmStretch(const Job& job)
    {
        const auto& r = job->render;
        if (editing || ! current(*job) || ! hasRoom(r))
            return;
        const auto bytes = r.memoryBytes();
        char duration[100], size[100];
        std::snprintf(duration, sizeof duration, "%.2f s to %.2f s  (%.2f x)", static_cast<double>(r.length) / base::kEngineRate,
                      static_cast<double>(r.frames()) / base::kEngineRate, r.paul.ratio);
        if (r.playsFromDrive())
            std::snprintf(size, sizeof size, "Plays from the drive, %.2f MiB on disk", static_cast<double>(r.wavBytes()) / 1048576.0);
        else
            std::snprintf(size, sizeof size, "%.2f MiB sample memory, %.2f MiB on disk",
                          static_cast<double>(bytes) / 1048576.0, static_cast<double>(r.wavBytes()) / 1048576.0);
        gui::MessageRequest request;
        request.title = "PAUL STRETCH";
        request.lines = {duration, size, "Save a new copy and load it on this track?"};
        request.buttons = {{"CANCEL"}, {"NEXT", gui::ButtonStyle::Primary}};
        request.onResult = [weak = weak_from_this(), job](int button) {
            if (const auto part = weak.lock(); button == 1 && part)
                part->nameEdit(job);
        };
        sh.ctx.host->showMessage(std::move(request));
    }

    bool nameEdit(const Job& job)
    {
        if (editing || ! current(*job))
            return false;
        const auto* ref = sh.project().sample(job->playback.sample);
        const auto stem = ref ? (! ref->name.empty() ? ref->name : fs::path(ref->path).stem().string()) : "SAMPLE";
        auto request = gui::popups::sampleName("SAVE SAMPLE", stem);
        if (! sh.ctx.host)
            return startEdit(job, request.text);
        request.onResult = [weak = weak_from_this(), job](int button, std::string_view name) {
            if (const auto part = weak.lock(); part && button == 1)
                part->startEdit(job, std::string(name));
        };
        sh.ctx.host->showDialog(std::move(request));
        return true;
    }

    void beginProgress(const Job& job, std::string title, std::string detail)
    {
        editing = true;
        normalizing = job->render.op == Edit::NormalizeTake;
        activeEdit = job;
        if (sh.ctx.host)
        {
            gui::ProgressRequest request {std::move(title), std::move(detail), true, {}};
            request.onCancel = [job] {
                job->popup = nullptr;
                job->progress.cancelled = true;
            };
            job->popup = sh.ctx.host->showProgress(std::move(request));
        }
    }

    bool startEdit(const Job& job, std::string name)
    {
        if (name.size() > 4 && domain::projects::extensionIs(fs::path(name), ".wav"))
            name.resize(name.size() - 4);
        if (editing || ! current(*job) || ! gui::popups::sampleNameError(name).empty() ||
            (job->render.op == Edit::Paul && ! hasRoom(job->render)))
            return false;
        auto& workers = sh.ctx.samples->edits();
        if (! workers.threads())
        {
            sh.toast("No sample edit worker available");
            return false;
        }
        const auto folder = sh.ctx.samples->folder(job->dir); // chosen before the dialogs: its stick may be out by now
        if (! folder.problem().empty())
        {
            sh.toast(folder.problem());
            return false;
        }
        if (job->render.op != Edit::Save && job->render.op != Edit::NormalizeTake)
            job->editName = name;
        beginProgress(job, job->render.op == Edit::Paul ? "PAUL STRETCH" : "SAVE SAMPLE", name);
        workers.run([job, folder, name = std::move(name)] {
            try
            {
                job->result = folder.write([&](const fs::path& dir) {
                    const auto& render = job->render;
                    auto made = job->render.write(dir, name, job->progress);
                    // A stretched selection keeps its bar count and takes longer to play.
                    if (made)
                        writeTempo(made.value(), render.op == Edit::Paul ? job->bpm / render.paul.ratio : job->bpm,
                                   render.frames(), render.sample->sampleRate);
                    return made;
                });
            }
            catch (...)
            {
                job->result = base::Result<fs::path>::failure("Not enough resources to edit the sample");
            }
        }, [weak = weak_from_this(), job] {
            if (const auto part = weak.lock())
                part->written(job);
        });
        return true;
    }

    void written(const Job& job)
    {
        if (job->popup)
            std::exchange(job->popup, nullptr)->done();
        if (activeEdit != job)
            return;
        if (job->progress.cancelled || ! job->result || ! current(*job))
        {
            activeEdit.reset();
            editing = normalizing = false;
            if (job->result)
                sh.toast("Saved " + job->result->filename().string());
            else if (! job->progress.cancelled)
                sh.toast(job->result.error().message);
            return;
        }
        if (job->render.op == Edit::NormalizeTake)
            return loadLiveEdit(job);
        const auto& file = job->result.value();
        if ((! job->render.trim() && job->render.op != Edit::Reverse && ! job->saveRecording) || ! job->replace)
            keepEditedTake(*job);
        if (! job->replace)
        {
            activeEdit.reset();
            editing = false;
            sh.toast("Saved " + file.filename().string());
            return;
        }
        sh.ctx.samples->pool().request({file, base::kEngineRate, true},
            [weak = weak_from_this(), job](base::Result<lib::SampleHandle> loaded, const lib::LoadInfo& info) {
                const auto part = weak.lock();
                if (! part || part->activeEdit != job)
                    return;
                part->activeEdit.reset();
                part->editing = false;
                if (loaded && part->current(*job))
                {
                    auto& tracks = part->sh.ctx.samples->tracks();
                    domain::SampleLoad load;
                    load.ref = tracks.refFor(job->result.value(), info, &part->sh.project());
                    if (! job->editName.empty())
                        load.ref.name = job->editName;
                    load.frames = loaded.value()->frames;
                    if (part->applyEdit(*job, load))
                    {
                        part->keepEditedTake(*job);
                        auto& slot = part->liveSlots[static_cast<std::size_t>(job->track)];
                        if (job->saveRecording && slot.scene == job->scene && slot.sample == job->playback.sample &&
                            slot.sample != load.ref.id)
                        {
                            slot.versions.push_back({load.ref.id, job->result.value()});
                            part->selectLiveVersion(job->track, slot.versions.back());
                        }
                        tracks.sync(part->sh.project(), base::SceneIndex {job->scene}, base::TrackIndex {job->track},
                                    base::kEngineRate);
                        part->sh.toast("Saved " + job->result->filename().string());
                        return;
                    }
                }
                part->sh.toast("Saved " + job->result->filename().string() + ". Load from BROWSE.");
            });
    }

    void keepEditedTake(const EditJob& job)
    {
        auto& slot = liveSlots[static_cast<std::size_t>(job.track)];
        if (job.saveRecording && slot.scene == job.scene && slot.sample == job.playback.sample)
            slot.unsaved = false;
        std::erase_if(takes, [&](const Take& t) {
            return t.scene == job.scene && t.track == job.track && t.sample == job.playback.sample;
        });
    }

    bool applyEdit(const EditJob& job, domain::SampleLoad& load)
    {
        const auto& r = job.render;
        if (job.saveRecording)
        {
            if (load.ref.id == job.playback.sample) // a lost take's own file again: the track plays it already
                return true;
            load.keepRegion = true;
            load.resetSlices = false;
            const domain::TrackSampleLoad item {job.track, load, {}};
            if (! domain::assignTrackSamples(sh.bus(), job.scene, {&item, 1}, "SAVE RECORDING"))
                return false;
            editedInto(job.scene, job.track, load.ref.id);
            return true;
        }
        if (r.op == Edit::Paul || r.trim() || r.op == Edit::Save)
        {
            if (selectionScene == job.scene && selection.track == job.track)
                selectionScene = -1;
        }
        else
            editedInto(job.scene, job.track, load.ref.id);
        if (r.op == Edit::Paul)
            return domain::assignStretchedSample(sh.bus(), job.scene, job.track, load, r.start, r.length, r.sample->frames);
        if (r.trim())
            return domain::assignTrimmedSample(sh.bus(), job.scene, job.track, load, r.start, r.sample->frames);
        load.keepRegion = r.op != Edit::Save;
        load.resetSlices = r.op == Edit::Save;
        const domain::TrackSampleLoad item {job.track, load, {}};
        const char* label = r.op == Edit::Save ? "SAVE SELECTION" : r.op == Edit::Reverse ? "REVERSE SELECTION" :
                            r.op == Edit::Silence ? "SILENCE SELECTION" :
                            r.op == Edit::FadeIn ? "FADE IN" : r.op == Edit::FadeOut ? "FADE OUT" : "NORMALIZE SAMPLE";
        return domain::assignTrackSamples(sh.bus(), job.scene, {&item, 1}, label);
    }

    // SELECTION TO PAD: the selection on another track, sharing this sample (domain/SampleEdits sendRegions).
    bool toPad(int scene, int track, int pad)
    {
        scene &= base::kScenes - 1;
        track &= base::kTracks - 1;
        const auto* b = sh.buffer(track);
        if (b == nullptr || b->frames <= 0)
            return false;
        const auto& from = selected(scene, track);
        if (from.track != track)
            return false;
        const domain::RegionSend send {pad, from.start, from.end - from.start};
        const auto name = "pad " + std::to_string(pad + 1);
        if (! domain::sendRegions(sh.bus(), scene, track, {&send, 1}, "SELECTION TO PAD"))
        {
            sh.toast("The selection cannot go to " + name);
            return false;
        }
        sh.toast("The selection is on " + name);
        return true;
    }

    bool autoTrim(const Job& job, int thresholdDb)
    {
        auto& workers = sh.ctx.samples->edits();
        if (! workers.threads())
        {
            sh.toast("No worker available for AUTO TRIM");
            return false;
        }
        struct Region { std::int64_t first = 0, last = 0; };
        auto region = std::make_shared<Region>();
        beginProgress(job, "AUTO TRIM", "Finding the audible region");
        workers.run([job, thresholdDb, region] {
            const base::os::ScopedDenormalsOff ftz;
            const auto& source = *job->render.sample.get();
            const auto start = job->render.start, end = start + job->render.length;
            const auto threshold = static_cast<float>(std::pow(10.0, std::clamp(thresholdDb, -90, -12) / 20.0));
            const auto audible = [&](std::int64_t frame) {
                return std::max(std::abs(dsp::sampleAt(source, 0, frame)),
                                std::abs(dsp::sampleAt(source, source.channels - 1, frame))) > threshold;
            };
            auto first = start, last = end;
            while (first < last && (! audible(first) || ! audible(last - 1)))
            {
                if (job->progress.cancelled)
                    return;
                const auto left = std::min(first + kChunk, last);
                while (first < left && ! audible(first))
                    ++first;
                const auto right = std::max(first, last - kChunk);
                while (last > right && ! audible(last - 1))
                    --last;
                job->progress.fraction = 1.0f - static_cast<float>(last - first) / static_cast<float>(end - start);
            }
            if (first == last)
                return;
            const int window = domain::slice::windowFrames(source);
            if (first > start)
                first = std::clamp(domain::slice::nearestZeroCrossing(source, first, window), start, first);
            if (last < end)
                last = std::clamp(domain::slice::nearestZeroCrossing(source, last, window), last, end);
            *region = {first, last};
        }, [weak = weak_from_this(), job, region] {
            const auto owner = weak.lock();
            if (! owner || owner->activeEdit != job)
                return;
            owner->editing = false;
            owner->activeEdit.reset();
            if (job->popup)
                std::exchange(job->popup, nullptr)->done();
            if (job->progress.cancelled || ! owner->current(*job) || ! owner->sh.ctx.host ||
                owner->sh.ctx.host->current().id != "sampling.edit")
                return;
            if (region->last <= region->first)
                return owner->sh.toast("No audio above the trim threshold");
            if (region->first == job->render.start && region->last - region->first == job->render.length)
                return owner->sh.toast("No quiet ends to trim");
            job->render.start = region->first;
            job->render.length = region->last - region->first;
            job->progress.fraction = 0;
            gui::MessageRequest request;
            request.title = "AUTO TRIM";
            request.lines.push_back("Keep frames " + std::to_string(region->first) + " through " +
                                    std::to_string(region->last - 1) + " in a new copy?");
            request.buttons = {{"CANCEL"}, {"TRIM", gui::ButtonStyle::Primary}};
            request.onResult = [weak, job](int button) {
                if (const auto part = weak.lock(); button == 1 && part)
                    part->nameEdit(job);
            };
            owner->sh.ctx.host->showMessage(std::move(request));
        });
        return true;
    }

    bool canApplyFileEdit(int scene, int track, std::uint64_t generation, const model::Playback& playback) const
    {
        const auto& current = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        return sh.bus().generation() == generation && current.playback == playback &&
               current.type == model::TrackType::Sample;
    }

    std::vector<LiveVersion>::iterator liveVersion(int track, const std::string& id)
    {
        auto& versions = liveSlots[static_cast<std::size_t>(track)].versions;
        return std::find_if(versions.begin(), versions.end(),
                            [&](const LiveVersion& version) { return version.sample == id; });
    }

    void selectLiveVersion(int track, const LiveVersion& version)
    {
        auto& slot = liveSlots[static_cast<std::size_t>(track)];
        slot.sample = version.sample;
        slot.refreshLoop = true;
        if (auto* take = takeOf(slot.scene, track))
        {
            take->file = version.file;
            take->rememberFile();
            take->sample = version.sample;
        }
    }

    bool overdubActive(int track) const noexcept
    {
        const auto* l = lane(track);
        if (l == nullptr)
            return false;
        const auto state = static_cast<cap::OverdubState>(l->overdubState.load(std::memory_order_acquire));
        return state == cap::OverdubState::Armed || state == cap::OverdubState::Recording;
    }
    // An OVERDUB pass has ended and the next frame builds it.
    bool overdubEnded(int track) const noexcept
    {
        const auto* l = lane(track);
        return l != nullptr &&
               static_cast<cap::OverdubState>(l->overdubState.load(std::memory_order_acquire)) == cap::OverdubState::Done &&
               l->overdubSeq.load(std::memory_order_relaxed) != builtOverdubSeq[static_cast<std::size_t>(track)];
    }
    int overdubbing() const noexcept // the track an OVERDUB is armed or recording on, −1 = none
    {
        for (int t = 0; t < base::kTracks; ++t)
            if (overdubActive(t))
                return t;
        return -1;
    }

    bool canOverdub(int t) const
    {
        const auto& slot = liveSlots[static_cast<std::size_t>(t)];
        const auto* l = lane(t);
        return l != nullptr && liveOpen && sh.ctx.engine != nullptr && sh.ctx.engine->playing() &&
               slot.scene >= 0 && sh.scene() == slot.scene && ! slot.sample.empty() && ! namingLive && ! normalizing && ! editing &&
               ! overdubBuilding && overdubbing() < 0 && plays(slot.scene, t, slot.sample) &&
               static_cast<cap::LiveState>(l->liveState.load(std::memory_order_acquire)) == cap::LiveState::Looping &&
               l->liveStretched.load(std::memory_order_relaxed) == 0; // the loop as recorded (take frames)
    }

    bool toggleOverdub(int t)
    {
        const auto& slot = liveSlots[static_cast<std::size_t>(t)];
        if (overdubActive(t))
        {
            control(ControlId::LiveOverdub, 0, false, slot.scene, t);
            return true;
        }
        if (! canOverdub(t))
            return false;
        if (const int source = liveSources[static_cast<std::size_t>(t)];
            source == model::input::kCodeSpecial || model::input::trackOf(source) == t)
        {
            sh.toast("Select another SOURCE for OVERDUB. This one would record the playing take again.");
            return false;
        }
        if (takeBusy())
            return false;
        if (otherPairBusy(t, liveSources[static_cast<std::size_t>(t)]))
        {
            sh.toast(kOnePair);
            return false;
        }
        control(ControlId::LiveInput, static_cast<float>(liveSources[static_cast<std::size_t>(t)]), false, t);
        return bridge() != nullptr && bridge()->control(ControlId::LiveOverdub, 0, true, slot.scene, t);
    }

    auto previousLayer(int t)
    {
        auto& slot = liveSlots[static_cast<std::size_t>(t)];
        return std::find_if(slot.layers.rbegin(), slot.layers.rend(),
                            [&](const OverdubLayer& layer) { return layer.result == slot.sample; });
    }
    bool canUndoLayer(int t)
    {
        return ! overdubBuilding && ! overdubActive(t) && previousLayer(t) != liveSlots[static_cast<std::size_t>(t)].layers.rend();
    }

    bool undoLayer(int t)
    {
        auto& slot = liveSlots[static_cast<std::size_t>(t)];
        if (slot.scene < 0 || overdubBuilding || overdubActive(t) || normalizing || ! plays(slot.scene, t, slot.sample))
            return false;
        const auto layer = previousLayer(t);
        if (layer == slot.layers.rend())
            return false;
        const auto* ref = sh.project().sample(layer->previous);
        const auto version = liveVersion(t, layer->previous);
        if (ref == nullptr || version == slot.versions.end() || sh.ctx.samples == nullptr)
            return false;
        const auto& tracks = sh.ctx.samples->tracks();
        const auto* sample = tracks.current(base::SceneIndex{slot.scene}, base::TrackIndex{t});
        if (sample == nullptr)
            return false;
        domain::SampleLoad load;
        load.ref = *ref;
        load.frames = sample->frames;
        load.keepRegion = true;
        const domain::TrackSampleLoad item {t, load, {}};
        sh.ctx.samples->keepLiveVoiceFor(slot.scene, t, load.ref.path);
        if (! domain::assignTrackSamples(sh.bus(), slot.scene, {&item, 1}, "UNDO OVERDUB LAYER"))
        {
            sh.ctx.samples->keepLiveVoiceFor(-1, -1, {});
            return false;
        }
        selectLiveVersion(t, *version);
        return true;
    }

    // Track t's OVERDUB pass, mixed into its take: `channels` / `side` as FinishedTake's (a mono input is one ring
    // channel, on both sides of a stereo take).
    void buildOverdub(int t, std::int64_t captureStart, std::int32_t nudge, int channels, int side)
    {
        const auto& slot = liveSlots[static_cast<std::size_t>(t)];
        if (captureStart < 0 || slot.scene < 0 || slot.length <= 0 || sh.ctx.samples == nullptr ||
            overdubBuilding || ! plays(slot.scene, t, slot.sample))
            return;
        auto& samples = *sh.ctx.samples;
        const base::SceneIndex scene {slot.scene};
        const base::TrackIndex track {t};
        auto sample = lib::SampleHandle::retain(samples.tracks().current(scene, track));
        const auto places = takePlaces();
        if (places.empty())
        {
            if (! nowhereToSave())
                sh.toast("Overdub capture could not be saved");
            return;
        }
        const auto start = slot.margin + nudge;
        if (! sample || start < 0 || slot.length > sample->frames - start)
            return;
        const auto original = slot.sample;
        const auto length = slot.length;
        const auto generation = sh.bus().generation();
        const auto ticket = ++overdubTicket;
        enum class Result { Failed, Silent, Written };
        struct Pass
        {
            Result result = Result::Failed;
            fs::path file;
        };
        auto pass = std::make_shared<Pass>();
        overdubBuilding = true;
        overdubTrack = t;
        hub->retain();
        std::shared_ptr<const cap::CaptureHub> capture(hub, [](const cap::CaptureHub* held) { held->release(); });
        samples.workers().run(
            [capture, sample, places, pass, captureStart, start, length, channels, side, bpm = slot.bpm] {
                using Made = base::Result<fs::path>;
                const auto& base = *sample.get();
                const auto outChannels = std::max(channels, static_cast<int>(base.channels));
                const auto edge = std::max<std::int64_t>(
                    1, std::min<std::int64_t>(length / 2, std::llround(base.sampleRate * 0.002)));
                const auto mix = [&](const fs::path& dir) -> Made {
                    bool audible = false;
                    const auto file = freeFile(dir, "LIVE OVERDUB");
                    const auto written = ! file.empty() && writeWav(file, base.sampleRate, outChannels, base.frames,
                        [&](std::int64_t at, int n, float* l, float* r) {
                            const auto first = std::max(at, start), last = std::min(at + n, start + length);
                            if (first < last &&
                                ! capture->ring.read(captureStart + first - start, static_cast<int>(last - first),
                                                     l + (first - at), r + (first - at)))
                                return false;
                            if (first < last && channels == 1) // a mono input: its channel on both sides
                                std::copy_n(side == 1 ? r + (first - at) : l + (first - at), last - first,
                                            side == 1 ? l + (first - at) : r + (first - at));
                            for (int i = 0; i < n; ++i)
                            {
                                const auto frame = at + i;
                                const auto a = dsp::sampleAt(base, 0, frame);
                                const auto b = dsp::sampleAt(base, base.channels - 1, frame);
                                if (frame < first || frame >= last)
                                {
                                    l[i] = a;
                                    r[i] = b;
                                    continue;
                                }
                                const auto distance = std::min(frame - start, start + length - 1 - frame);
                                const float gain = static_cast<float>(std::min(distance, edge)) / static_cast<float>(edge);
                                const float left = l[i] * gain, right = r[i] * gain;
                                audible |= left != 0.0f || right != 0.0f;
                                l[i] = left == 0.0f ? a : std::clamp(a + left, -1.0f, 1.0f);
                                r[i] = right == 0.0f ? b : std::clamp(b + right, -1.0f, 1.0f);
                            }
                            return true;
                        }, platform::shared::WavSampleFormat::Float32);
                    if (! written)
                        return Made::failure("Overdub capture could not be saved");
                    pass->result = audible ? Result::Written : Result::Silent;
                    if (audible)
                        writeTempo(file, bpm, base.frames, base.sampleRate); // the take's tempo, as its own file's
                    else
                        removeTake(file);
                    return file;
                };
                for (const auto& place : places)
                {
                    if (auto made = place.write(mix))
                    {
                        pass->file = std::move(made).value();
                        return;
                    }
                    pass->result = Result::Failed; // also a file that went out with its stick
                }
            },
            [weak = weak_from_this(), pass, scene, track, original, ticket, generation] {
                const auto owner = weak.lock();
                const auto& file = pass->file;
                if (! owner || owner->overdubTicket != ticket)
                {
                    if (pass->result == Result::Written)
                        removeTake(file);
                    return;
                }
                if (pass->result != Result::Written)
                {
                    owner->overdubBuilding = false;
                    owner->overdubTrack = -1;
                    owner->sh.toast(pass->result == Result::Silent ? "The overdub was silent"
                                                                   : "Overdub capture could not be saved");
                    return;
                }
                owner->sh.ctx.samples->pool().request({file, base::kEngineRate, true},
                    [weak, file, scene, track, original, ticket, generation](base::Result<lib::SampleHandle> loaded,
                                                                            const lib::LoadInfo& info) {
                        const auto part = weak.lock();
                        if (part && part->overdubTicket == ticket)
                        {
                            part->overdubBuilding = false;
                            part->overdubTrack = -1;
                            auto& now = part->liveSlots[static_cast<std::size_t>(track.value())];
                            if (loaded && part->sh.bus().generation() == generation && now.scene == scene.value() &&
                                now.sample == original && part->plays(scene.value(), track.value(), original))
                            {
                                domain::SampleLoad load;
                                load.ref = part->sh.ctx.samples->tracks().refFor(file, info, &part->sh.project());
                                load.frames = loaded.value()->frames;
                                load.keepRegion = true;
                                const domain::TrackSampleLoad item {track.value(), load, {}};
                                part->sh.ctx.samples->keepLiveVoiceFor(scene.value(), track.value(), load.ref.path);
                                if (domain::assignTrackSamples(part->sh.bus(), scene.value(), {&item, 1}, "LIVE OVERDUB"))
                                {
                                    constexpr std::size_t kLayers = 8;
                                    if (now.layers.size() >= kLayers)
                                        now.layers.erase(now.layers.begin());
                                    now.layers.push_back({original, load.ref.id});
                                    now.versions.push_back({load.ref.id, file});
                                    if (part->takeOf(scene.value(), track.value()) == nullptr)
                                        part->takes.push_back({scene.value(), track.value(), file, now.playback,
                                                               now.slices, true, part->snapshotSerial(), load.ref.id});
                                    now.unsaved = true;
                                    part->selectLiveVersion(track.value(), now.versions.back());
                                    part->sh.toast(file.parent_path() == part->recordings()
                                                       ? "Overdub added"
                                                       : "Overdub added. " + part->noStick() + ": it is on INTERNAL");
                                    return;
                                }
                                part->sh.ctx.samples->keepLiveVoiceFor(-1, -1, {});
                            }
                        }
                        removeTake(file);
                    });
            });
    }

    void frame()
    {
        if (activeEdit && activeEdit->popup)
            activeEdit->popup->set(activeEdit->progress.fraction.load(std::memory_order_relaxed));
        if (hub != nullptr && ! installed)
            installHub();
        flushControls();
        // The SOURCE's channels of the external interface are converted whatever THRU tracks use (the ring, the
        // monitor and the meters read them, PRE-ROLL and LIVE SAMPLING need their past): every track's live input
        // while LIVE SAMPLING is open or a live take is on its way.
        if (auto* ext = sh.ctx.extAudio)
        {
            std::uint64_t usb = ExtAudioHost::usbInputsOf(setting(gui::screens::kSmpSource));
            bool live = liveOpen;
            for (int t = 0; t < base::kTracks && ! live; ++t)
                live = laneBusy(t) || overdubActive(t);
            for (int t = 0; live && t < base::kTracks; ++t)
                usb |= ExtAudioHost::usbInputsOf(liveSources[static_cast<std::size_t>(t)]);
            ext->setExtraInputs(usb);
        }
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& slot = liveSlots[static_cast<std::size_t>(t)];
            // The live take off its track (another sample there now): no more loop triggers of it.
            if (slot.scene >= 0 && ! slot.sample.empty() && ! plays(slot.scene, t, slot.sample))
            {
                const auto& id = sh.project().scenes[static_cast<std::size_t>(slot.scene)]
                                     .tracks[static_cast<std::size_t>(t)].playback.sample;
                if (const auto version = liveVersion(t, id); version != slot.versions.end())
                    selectLiveVersion(t, *version);
                else
                {
                    control(ControlId::LiveUnload, 0, false, t);
                    forgetLive(t);
                    continue;
                }
            }
            if (slot.refreshLoop && slot.scene >= 0 && sh.ctx.samples != nullptr)
            {
                const base::SceneIndex scene {slot.scene};
                const base::TrackIndex track {t};
                const auto& tracks = sh.ctx.samples->tracks();
                const auto* ref = sh.project().sample(slot.sample);
                // Installing another sample fades the playing head. Restart the live loop after its new buffer arrives.
                if (ref != nullptr && ! tracks.loading(scene, track) && tracks.current(scene, track) != nullptr &&
                    tracks.path(scene, track) == ref->path)
                {
                    slot.refreshLoop = false;
                    control(ControlId::LiveTakeReady, static_cast<float>(slot.seq), true, t);
                }
            }
        }
        if (auto* host = sh.ctx.host) // the tiles' UNSAVED TAKE badge, HOME's swap guard
        {
            auto& state = host->state();
            const int scene = sh.scene();
            for (int t = 0; t < base::kTracks; ++t)
                state.tracks[static_cast<std::size_t>(t)].unsavedTake = unsavedAt(scene, t);
            if (const auto take = gui::screens::takeInFlight(hub); take != state.take)
            {
                state.take = take;
                host->requestRedraw();
            }
        }
        if (hub == nullptr)
            return;
        const auto& st = hub->status;
        const std::int64_t head = hub->ring.head();
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto i = static_cast<std::size_t>(t);
            const auto& l = st.lane(t);
            if (armIds[i] != 0)
            {
                // The engine has the arm once the lane echoes the request (taken: the state names the slot from then
                // on; refused: nothing is coming) or names the slot. The echo is stored after the state: read it first.
                const bool echoed = l.liveArmAck.load(std::memory_order_acquire) == armIds[i];
                const auto state = static_cast<cap::LiveState>(l.liveState.load(std::memory_order_acquire));
                if (echoed || ((state == cap::LiveState::Armed || state == cap::LiveState::Recording) &&
                               l.liveScene.load(std::memory_order_relaxed) == armScenes[i]))
                    armIds[i] = 0;
            }
            auto& slot = liveSlots[i];
            // Undo and redo of NUDGE change the model without a knob command. Keep the loop's locks aligned, without
            // touching a new arm or a manually edited region of a different length.
            if (slot.scene >= 0 && ! slot.sample.empty() && ownsLiveWindow(t))
            {
                const auto& p = sh.project().scenes[static_cast<std::size_t>(slot.scene)].tracks[i].playback;
                if (p.start == p.loopStart && p.length == slot.length && p.start >= 0 && p.start <= 2 * slot.margin &&
                    p.start - slot.margin != liveNudges[i])
                    nudgeLive(t, static_cast<int>(p.start - slot.margin), edit::Coalesce::No);
            }
            if (overdubActive(t) && sh.scene() != slot.scene)
                control(ControlId::LiveOverdub, 0, false, slot.scene, t);
            if (static_cast<cap::OverdubState>(l.overdubState.load(std::memory_order_acquire)) == cap::OverdubState::Done)
            {
                const auto pass = l.overdubSeq.load(std::memory_order_relaxed);
                if (pass != builtOverdubSeq[i])
                {
                    builtOverdubSeq[i] = pass;
                    buildOverdub(t, l.overdubStart.load(std::memory_order_relaxed),
                                 l.overdubNudge.load(std::memory_order_relaxed),
                                 l.overdubChannels.load(std::memory_order_relaxed),
                                 l.overdubSide.load(std::memory_order_relaxed));
                }
            }
        }
        // SAMPLING: a take whose end is known and written.
        const auto seq = st.takeSeq.load(std::memory_order_acquire);
        if (seq != builtSeq && static_cast<cap::RecState>(st.state.load(std::memory_order_acquire)) == cap::RecState::Done)
        {
            const auto start = st.takeStart.load(std::memory_order_relaxed), end = st.takeEnd.load(std::memory_order_relaxed);
            if (start >= 0 && end > start && head >= end)
            {
                builtSeq = seq;
                const int scene = st.takeScene.load(std::memory_order_relaxed) & (base::kScenes - 1);
                const int track = st.takeTrack.load(std::memory_order_relaxed) & (base::kTracks - 1);
                const int channels = st.takeChannels.load(std::memory_order_relaxed) == 1 ? 1 : 2;
                const double bpm = st.takeBars.load(std::memory_order_relaxed) > 0
                                       ? static_cast<double>(st.takeBpm.load(std::memory_order_relaxed)) : 0.0;
                const auto side = st.takeSide.load(std::memory_order_relaxed);
                if (const auto file = writeTake(scene, track, start, end - start, channels, nullptr, side); ! file.empty())
                {
                    if (bpm > 0.0)
                        writeTempo(file, bpm, end - start, hub->sampleRate, true);
                    loadTake(scene, track, file);
                }
                else
                    sh.toast("The recording could not be saved");
            }
        }
        // LIVE SAMPLING: a finished take is noted the frame its record appears (its slot outlives the next arm and the
        // next three takes' ends) and built once the ring holds its trailing beat, whatever the live state is by
        // then: REC again in that beat arms the next take and keeps this one. The take buffer keeps one beat (the
        // margin) on each side (SMP-024), also where that beat or a RETRO window begins before the ring's first frame
        // (silence there, writeTake), so the loop's START = margin + nudge is the window's first frame.
        {
            // Every slot whose take is not noted yet, oldest first. A slot being written now is noted the next frame.
            std::array<cap::FinishedTake, cap::kFinishedSlots> found {};
            int n = 0;
            for (int k = 0; k < cap::kFinishedSlots; ++k)
                if (cap::FinishedTake f; readFinishedSlot(st, k, f) && fresh(f.seq))
                {
                    // Into place, oldest first: at most kFinishedSlots records (std::sort's insertion pass trips GCC
                    // 13's -Warray-bounds on this array in the release build).
                    auto at = static_cast<std::size_t>(n++);
                    for (; at > 0 && f.seq - forgotLiveSeq < found[at - 1].seq - forgotLiveSeq; --at)
                        found[at] = found[at - 1];
                    found[at] = f;
                }
            for (int k = 0; k < n; ++k)
            {
                const auto& f = found[static_cast<std::size_t>(k)];
                notedLive[notedNext++ % notedLive.size()] = f.seq;
                if (f.length > 0)
                    finishedLive.push_back(f);
            }
        }
        while (! finishedLive.empty() &&
               head >= finishedLive.front().start + finishedLive.front().length + finishedLive.front().margin)
        {
            const auto f = finishedLive.front();
            finishedLive.erase(finishedLive.begin());
            const std::int64_t margin = f.margin;
            const auto from = f.start - margin;
            const auto to = f.start + f.length + margin;
            const int scene = f.scene & (base::kScenes - 1);
            const int track = f.track & (base::kTracks - 1);
            const int channels = f.channels == 1 ? 1 : 2; // the take's input: mono = one ring channel (f.side)
            if (const auto file = writeTake(scene, track, from, to - from, channels, &f, f.side); ! file.empty())
            {
                if (overdubTrack == track) // a pass of the take this one replaces: not mixed into it
                    forgetLive(track);
                auto& slot = liveSlots[static_cast<std::size_t>(track)];
                slot.scene = scene;
                slot.seq = f.seq;
                slot.unsaved = true;
                slot.length = f.length;
                slot.margin = margin;
                slot.bpm = static_cast<double>(f.bpm);
                slot.sample.clear();
                newest = track;
                loadTake(scene, track, file, &f);
            }
            else
                sh.toast("The recording could not be saved");
        }
    }

    const gui::screens::SamplingView* fill()
    {
        view.hub = hub;
        view.unsaved = 0;
        const int scene = sh.scene();
        view.finishingTrack = -1;
        if (hub != nullptr)
        {
            const auto& st = hub->status;
            if (static_cast<cap::RecState>(st.state.load(std::memory_order_acquire)) == cap::RecState::Done &&
                st.takeSeq.load(std::memory_order_acquire) != builtSeq && st.takeScene.load() == scene)
                view.finishingTrack = st.takeTrack.load();
        }
        view.otherLiveUnsaved = false;
        view.liveTrack = newest >= 0 && liveSlots[static_cast<std::size_t>(newest)].scene == scene ? newest : -1;
        for (const auto& t : takes)
        {
            if (t.scene == scene && unsaved(t))
                view.unsaved |= 1u << t.track;
            if (t.live && ! t.sample.empty() && ! (t.scene == scene && t.track == view.liveTrack) && unsaved(t))
                view.otherLiveUnsaved = true;
        }
        view.liveUnsaved = view.liveTrack >= 0 && liveSlots[static_cast<std::size_t>(newest)].unsaved;
        view.liveTakes = view.renameTracks = view.normalizeTracks = view.overdubTracks = view.undoLayerTracks = 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (liveSlots[static_cast<std::size_t>(t)].scene != scene)
                continue;
            const auto bit = 1u << t;
            view.liveTakes |= bit;
            const bool editable = canNormalize(t);
            view.normalizeTracks |= editable ? bit : 0u;
            const auto& slot = liveSlots[static_cast<std::size_t>(t)];
            if (editable && sh.ctx.nameSample && ! pendingAt(scene, t) && plays(scene, t, slot.sample))
                view.renameTracks |= bit;
            view.overdubTracks |= canOverdub(t) ? bit : 0u;
            view.undoLayerTracks |= canUndoLayer(t) ? bit : 0u;
        }
        const int recording = overdubbing();
        view.overdubActive = recording >= 0;
        view.overdubBuilding = overdubBuilding;
        view.overdubTrack = recording >= 0 ? recording : (overdubBuilding ? overdubTrack : -1);
        for (std::size_t t = 0; t < view.liveSources.size(); ++t)
            view.liveSources[t] = static_cast<std::uint8_t>(liveSources[t]);
        view.settings = settings;
        view.selection = selected(scene, sh.track());
        if (sh.ctx.engine != nullptr)
        {
            const auto feed = sh.ctx.engine->feed();
            // The tempo the bars run at: a followed source's as the BPM readout shows it (the block's tempo moves
            // every block while the follower steers its phase), else the stored one.
            view.bpm = feed.syncBpm > 0 ? static_cast<double>(feed.syncBpm)
                                        : (feed.bpm > 0 ? static_cast<double>(feed.bpm) : 120.0);
            view.ppq = feed.ppq;
            view.playing = feed.playing;
        }
        return &view;
    }

    std::uint64_t snapshotSerial() const
    {
        return sh.ctx.document ? sh.ctx.document->snapshotSerial() : 0;
    }

    // UNLOAD of track t's live take: its slot gets the track's sample from before the take back (the take stays in
    // Recordings/), unless another sample has replaced the take since.
    bool unloadLive(int track)
    {
        if (track < 0 || liveSlots[static_cast<std::size_t>(track)].scene < 0)
            return false;
        const auto slot = liveSlots[static_cast<std::size_t>(track)];
        const int scene = slot.scene;
        control(ControlId::LiveUnload, 0, false, track);
        const bool onTrack = ! slot.sample.empty() && plays(scene, track, slot.sample);
        std::erase_if(takes, [&](const Take& t) { return t.live && t.scene == scene && t.track == track; });
        forgetLive(track);
        if (onTrack)
            domain::restoreSample(sh.bus(), scene, track, slot.playback, slot.slices, "UNLOAD TAKE");
        return true;
    }

    // The unsaved take of (scene, track) stays on its track as recorded: it is in Recordings/ already.
    bool keep(int scene, int track)
    {
        const auto* take = takeOf(scene, track);
        if (take == nullptr || ! unsaved(*take))
            return false;
        if (! onDisk(take->file))
            return true;
        const auto id = take->sample;
        kept(scene, track, id);
        sh.toast("Saved to Recordings/");
        return true;
    }

    bool discard(int track, int scene)
    {
        auto* t = takeOf(scene & (base::kScenes - 1), track & (base::kTracks - 1));
        if (t == nullptr || ! unsaved(*t)) // another sample has replaced it: that one stays
            return false;
        const Take take = *t;
        std::erase_if(takes, [&](const Take& o) { return o.scene == take.scene && o.track == take.track; });
        domain::restoreSample(sh.bus(), take.scene, take.track, take.playback, take.slices, "DISCARD RECORDING");
        // A save or recovery snapshot may already name the take. Restore the pad in
        // that case but keep the file, just as when SLICE copied it to another pad.
        const auto* doc = sh.ctx.document;
        const bool protectedTake = doc && (doc->snapshotPending() || doc->fileEditInProgress() ||
                                           take.snapshot != doc->snapshotSerial());
        if (! protectedTake && (take.sample.empty() || ! playsAnywhere(take.sample)) && take.unchanged())
        {
            if (sh.ctx.samples)
                sh.ctx.samples->pool().moved(take.file, {});
            removeTake(take.file);
            rewindNumber(take.file);
        }
        if (take.live && liveSlots[static_cast<std::size_t>(take.track)].scene == take.scene)
        {
            control(ControlId::LiveUnload, 0, false, take.track);
            forgetLive(take.track);
        }
        return true;
    }
};
} // namespace

void registerSampling(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SamplingPart>(sh);
    r.addView("sampling.recordingName", [part] { return static_cast<const void*>(part->recordingName()); });
    r.addView("sampling.saveName", [part] { return static_cast<const void*>(part->selectionName()); });
    r.addView("sampling", [part] { return static_cast<const void*>(part->fill()); });
    r.addFrame([part](double) {
        part->frame();
        if (part->keepSelection && part->sh.ctx.host != nullptr)
            if (const auto id = part->sh.ctx.host->current().id; id != "track.playback.setSlice" && id != "sampling.edit")
                part->keepSelection = false; // left for good
    });
    const std::weak_ptr<SamplingPart> self = part;
    if (sh.ctx.bus != nullptr)
    {
        sh.ctx.bus->setGuard([self](const edit::Command& c) {
            const auto p = self.lock();
            return p && p->refuses(c);
        });
        part->opened = sh.ctx.bus->subscribe([self](const edit::ChangeSet& c) {
            if (const auto p = self.lock(); p && c.touches(edit::Structure::Project))
                p->projectReplaced();
        });
    }
    sh.ctx.sampleMoved = [self, browse = std::move(sh.ctx.sampleMoved)](const fs::path& from, const fs::path& to) {
        if (const auto p = self.lock())
            p->moved(from, to);
        if (browse)
            browse(from, to);
    };
    sh.ctx.projectChangeBlocked = [self] {
        const auto p = self.lock();
        return p ? p->projectChangeBlocked() : std::string();
    };
    sh.ctx.sceneImportBlocked = [self](int scene) {
        const auto p = self.lock();
        return p ? p->sceneImportBlocked(scene) : std::string();
    };
    sh.ctx.unsavedTakes = [self] {
        const auto p = self.lock();
        return p && p->anyUnsaved();
    };
    r.addCommand("sampling.screen", [part](const gui::UiCommand& c) {
        part->samplingOpen = c.a != 0;
        if (part->samplingOpen)
            part->enableMeter();
        if (! part->samplingOpen)
            part->keepSelection = c.b != 0;
        else if (! std::exchange(part->keepSelection, false))
            part->selectionScene = -1; // the whole sample
        part->screenPending = part->monitorPending = true;
        part->flushControls();
        return true;
    });
    r.addCommand("sampling.record", [part](const gui::UiCommand& c) {
        if (part->takeBusy() || part->takeEnded() || ! part->ready() || part->nowhereToSave())
            return false;
        if (part->sh.auditionTrack >= 0) // it would sound through the take, and into it with RESAMPLE
        {
            part->sh.auditionTrack = -1;
            part->sh.auditionBuffer = nullptr;
            if (part->sh.ctx.samples != nullptr)
                part->sh.ctx.samples->preview().stop();
        }
        return part->control(ControlId::SamplingRec, 0, true, c.b & (base::kScenes - 1), c.a & (base::kTracks - 1));
    });
    r.addCommand("sampling.stop", [part](const gui::UiCommand& c) {
        part->control(ControlId::SamplingRec, 0, false, c.b & (base::kScenes - 1), c.a & (base::kTracks - 1));
        return true;
    });
    r.addCommand("sampling.drop", [part](const gui::UiCommand& c) {
        part->control(ControlId::SamplingDrop, 0, false, c.b & (base::kScenes - 1), c.a & (base::kTracks - 1));
        return true;
    });
    r.addCommand("sampling.discard", [part](const gui::UiCommand& c) { return part->discard(c.a, c.b); });
    // SAVE… names the whole recording. An unchanged suggestion keeps it in place without a file operation.
    r.addCommand("sampling.keep", [part](const gui::UiCommand& c) {
        const int track = c.a & (base::kTracks - 1), scene = c.b & (base::kScenes - 1);
        if (part->sh.ctx.host)
            return part->nameTake(scene, track, false);
        const auto* take = part->takeOf(scene, track);
        if (! take || take->sample.empty() || ! part->unsaved(*take))
            return false;
        const auto id = take->sample;
        part->kept(scene, track, id);
        return true;
    });
    // EDIT (sampling.editList): a = track, b = scene. SAVE SELECTION: the name rides on the id, c = 1 SAVE & REPLACE.
    r.addCommand("sampling.normalize", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::Normalize);
    });
    r.addCommand("sampling.normalizeWhole", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::NormalizeWhole);
    });
    r.addCommand("sampling.zeroSnap", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::ZeroSnap);
    });
    r.addCommand("sampling.trim", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::Trim);
    });
    r.addCommand("sampling.autoTrim", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::AutoTrim);
    });
    r.addCommand("sampling.paulStretch", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::Paul);
    });
    r.addCommand("sampling.reverse", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::Reverse);
    });
    r.addCommand("sampling.fadeIn", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::FadeIn);
    });
    r.addCommand("sampling.fadeOut", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::FadeOut);
    });
    // START / END are local. BAR (thousandths) and BPM (hundredths) set the track's source tempo.
    r.addCommand("sampling.select", [part](const gui::UiCommand& c) { return part->select(c.a, c.b, c.c); });
    r.addCommand("sampling.bars", [part](const gui::UiCommand& c) { return part->setTempo(c.a, c.b / 1000.0, false); });
    r.addCommand("sampling.bpm", [part](const gui::UiCommand& c) { return part->setTempo(c.a, c.b / 100.0, true); });
    r.addCommand("sampling.autoBpm", [part](const gui::UiCommand& c) {
        return domain::setSampleBpm(part->sh.bus(), part->sh.scene(), c.a, 0.0);
    });
    r.addCommand("sampling.usePlayback", [part](const gui::UiCommand& c) { return part->usePlayback(c.b, c.a); });
    r.addCommand("sampling.silence", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, Edit::Silence);
    });
    r.addCommand("sampling.toPad", [part](const gui::UiCommand& c) { return part->toPad(c.b, c.a, c.c); });
    r.addCommand("sampling.saveRecording.", [part](const gui::UiCommand& c) {
        const auto name = c.id.substr(std::string_view("sampling.saveRecording.").size());
        return part->saveRecording(c.b, c.a, name, c.c == 1);
    });
    r.addCommand("sampling.saveSelection.", [part](const gui::UiCommand& c) {
        const auto name = c.id.substr(std::string_view("sampling.saveSelection.").size());
        return part->edit(c.b, c.a, Edit::Save, name, c.c == 1);
    });
    r.addCommand("sampling.set", [part](const gui::UiCommand& c) {
        if (c.a < 0 || c.a >= gui::screens::kSamplingSettings)
            return false;
        if (c.a == gui::screens::kSmpSource && part->takeBusy())
            return false;
        if (c.a == gui::screens::kLiveNudge) // the screen's track's
        {
            part->nudgeLive(part->screenTrack(), c.b, edit::Coalesce::Yes);
            return true;
        }
        const int value = c.a == gui::screens::kLiveStart ? std::clamp(c.b, 0, cap::kLiveLastStart) : c.b;
        part->settings[static_cast<std::size_t>(c.a)] = static_cast<float>(value);
        part->send(static_cast<SamplingSetting>(c.a));
        if (c.a == gui::screens::kLiveRetro)
            part->retroRing();
        if (c.a == gui::screens::kLiveTrack) // its NUDGE on the knob; its input monitored, in the ring
        {
            part->settings[gui::screens::kLiveNudge] =
                static_cast<float>(part->liveNudges[static_cast<std::size_t>(part->screenTrack())]);
            if (part->liveOpen)
                part->send(gui::screens::kSmpSource);
        }
        // INPUT MONITOR: the monitor follows it while LIVE SAMPLING is open, and SOURCE while SAMPLING/EDIT is.
        if (c.a == gui::screens::kLiveMonitor || c.a == gui::screens::kSmpSource)
        {
            part->monitorPending = true;
            part->flushControls();
        }
        return true;
    });
    r.addCommand("live.screen", [part](const gui::UiCommand& c) {
        part->liveOpen = c.a != 0;
        part->openPending = part->liveOpen;
        if (! part->liveOpen)
        {
            part->closePending = true;
            // Keep protecting an arm in flight until the engine acknowledges it. LIVE off leaves a running take alone.
            if (part->bridge() == nullptr)
                part->armIds = {};
        }
        part->monitorPending = true;
        part->send(gui::screens::kSmpSource); // the screen's track's input while open, SAMPLING/EDIT's after
        part->flushControls();
        part->retroRing();
        if (part->liveOpen)
            part->enableMeter();
        return true;
    });
    // a = scene, b = track; c = 1: a pad's arm (the stock unit's LIVE SAMPLING): while stopped the take starts at once,
    // not with PLAY. Several tracks record at the same time from one input pair (another pair: refused, a toast).
    r.addCommand("live.arm", [part](const gui::UiCommand& c) {
        const int scene = c.a & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        const auto t = static_cast<std::size_t>(track);
        if (part->overdubActive(track) || (part->overdubBuilding && part->overdubTrack == track) || part->takeBusy() ||
            ! part->ready() || part->nowhereToSave())
            return false;
        const int input = part->liveSources[t];
        if (part->otherPairBusy(track, input))
        {
            part->sh.toast(kOnePair);
            return false;
        }
        const std::uint32_t id = part->armId % 0xFFFFFFu + 1u;
        if (! part->control(ControlId::LiveInput, static_cast<float>(input), false, track) ||
            ! part->control(ControlId::LiveArm, static_cast<float>(id), c.c == 1, scene, track))
            return false; // the engine's queue is full: nothing armed, so no echo would ever free a held slot
        part->armId = id;
        part->armIds[t] = id;
        part->armScenes[t] = scene;
        return true;
    });
    // a = scene, b = track: its take disarmed, or ended on the next PATTERN QUANTIZE boundary (the shorter take is
    // kept).
    r.addCommand("live.disarm", [part](const gui::UiCommand& c) {
        const int track = c.b & (base::kTracks - 1);
        part->disarmPending |= 1u << track;
        part->flushControls();
        if (part->bridge() == nullptr)
            part->armIds[static_cast<std::size_t>(track)] = 0;
        return true;
    });
    // a = frames; b = track + 1 (0: the newest live take).
    r.addCommand("live.nudge", [part](const gui::UiCommand& c) {
        // A direct position is a complete edit. Only successive knob ticks form a gesture.
        part->nudgeLive(part->targetOf(c.b), c.a, edit::Coalesce::No);
        return true;
    });
    // a = track, b = its SOURCE for its live takes (model/InputCodes.h; 3 = RESAMPLE, 52 … a track): fixed while a take
    // of the track is armed, records or overdubs.
    r.addCommand("live.source", [part](const gui::UiCommand& c) {
        const int track = c.a & (base::kTracks - 1);
        const auto t = static_cast<std::size_t>(track);
        if (part->laneBusy(track) || part->overdubActive(track) || part->armIds[t] != 0)
            return false;
        part->liveSources[t] = model::input::clampSamplerCode(c.b);
        part->control(ControlId::LiveInput, static_cast<float>(part->liveSources[t]), false, track);
        if (part->liveOpen && track == part->screenTrack())
            part->send(gui::screens::kSmpSource);
        return true;
    });
    // UNLOAD: the newest live take off its own slot (the header), whatever scene and track the screen names.
    r.addCommand("live.unload", [part](const gui::UiCommand&) { return part->unloadLive(part->newest); });
    // LIVE SAMPLING's UNLOAD of the selected track (the stock unit's: at once, no question): the live take's own slot
    // as live.unload; another track's sample leaves it as BROWSE's unload does (its playback settings stay), with any
    // unsaved take there. Undoable. Refused while a take is on its way to the slot.
    r.addCommand("live.unloadTrack", [part](const gui::UiCommand& c) {
        const int scene = c.a & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        if (part->pendingAt(scene, track))
            return false;
        const auto& slot = part->liveSlots[static_cast<std::size_t>(track)];
        if (slot.scene == scene && ! slot.sample.empty() && part->plays(scene, track, slot.sample))
            return part->unloadLive(track);
        if (part->sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)]
                .playback.sample.empty())
            return false;
        std::erase_if(part->takes, [&](const Take& t) { return t.scene == scene && t.track == track; });
        if (slot.scene == scene)
        {
            part->control(ControlId::LiveUnload, 0, false, track);
            part->forgetLive(track);
        }
        return domain::unloadSample(part->sh.bus(), scene, track);
    });
    // a = track + 1 (0: the newest live take).
    r.addCommand("live.rename", [part](const gui::UiCommand& c) {
        const int track = c.a == 0 ? part->newest : part->targetOf(c.a);
        return track >= 0 && part->nameTake(part->sh.scene(), track, true);
    });
    r.addCommand("live.normalize", [part](const gui::UiCommand& c) { return part->normalizeLive(part->targetOf(c.a)); });
    r.addCommand("live.overdub", [part](const gui::UiCommand& c) { return part->toggleOverdub(part->targetOf(c.a)); });
    r.addCommand("live.undoLayer", [part](const gui::UiCommand& c) { return part->undoLayer(part->targetOf(c.a)); });
    r.addCommand("live.saveAll", [part](const gui::UiCommand&) {
        const auto saved = std::erase_if(part->takes, [&](const Take& t) {
            return t.live && ! t.sample.empty() && part->unsaved(t) && part->onDisk(t.file);
        });
        if (saved == 0)
            return false;
        for (int t = 0; t < base::kTracks; ++t)
            if (auto& slot = part->liveSlots[static_cast<std::size_t>(t)]; part->takeOf(slot.scene, t) == nullptr)
                slot.unsaved = false;
        part->sh.toast("Live takes saved to Recordings/");
        return true;
    });
    // LIVE SAMPLING's SAVE of the selected track (the stock unit's: at once, no name asked): its unsaved take, live
    // or SAMPLING/EDIT's, stays as it is in Recordings/ (sampling.keep).
    r.addCommand("live.saveTrack", [part](const gui::UiCommand& c) {
        const int scene = c.a & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        return part->unsavedAt(scene, track) && part->keep(scene, track);
    });
    // The newest live take's.
    r.addCommand("live.save", [part](const gui::UiCommand&) {
        if (part->newest < 0 || part->liveSlots[static_cast<std::size_t>(part->newest)].sample.empty())
            return false;
        // The take is already in Recordings/ (every live take is written there): it is no longer unsaved.
        auto& slot = part->liveSlots[static_cast<std::size_t>(part->newest)];
        if (const auto* take = part->takeOf(slot.scene, part->newest); take != nullptr && take->live && ! part->onDisk(take->file))
            return true;
        std::erase_if(part->takes, [&](const Take& t) {
            return t.live && t.scene == slot.scene && t.track == part->newest;
        });
        slot.unsaved = false;
        part->sh.toast("Saved to Recordings/");
        return true;
    });
}
} // namespace app::track
