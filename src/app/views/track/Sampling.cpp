// SAMPLING/EDIT and LIVE SAMPLING (sampling/Commands.md, SamplingView.h): the app's sampling session. It owns the
// capture hub (allocated on the first REC or arm, or when RETRO is on with LIVE SAMPLING open; installed in the
// engine's SamplingStage through the bridge), sends the session values the screens set (sampling.set) as the stage's
// ControlIds, and watches the hub's status once per frame: a finished take (sampling: Done; live: the status's
// FinishedTake records, noted the frame they appear and built once the ring holds the trailing beat, so REC again in
// that beat cannot lose one) is copied out of the ring, written to <library>/Recordings/ as a 16-bit WAV, decoded onto
// its track and assigned through domain/SampleEdits (one undo step). A live take is then reported to the LiveSampler
// (LiveTakeReady) so LOOP AFTER REC starts at the next boundary.
//
// A take stays "unsaved" (RECORDED TEMP., SMP-010) until it is saved or discarded: DISCARD puts the track's previous
// sample and slices back (undoable) and deletes the file. v2 writes the take into Recordings/ at once (v1 kept a part
// file until SAVE); live.save marks it saved.
//
// Takes own their slot (scene, track) — a take is the track's only while the track plays it:
//   - An unsaved take whose track no longer plays it (another sample loaded, the assignment undone) is not unsaved:
//     no badge, no DISCARD. The live take is then off its track: the LiveSampler stops its loop triggers.
//   - Protected: a slot with an unsaved take, or with a take on its way (SAMPLING in standby or recording, a live take
//     armed or recording, a finished one not on its track yet). The bus guard refuses any edit that replaces such a
//     slot's track or scene whole (a swap, a paste, a delete, an import, the undo or redo of one): the take would land
//     on, or be discarded over, another track. The UI's UNSAVED TAKE flags (HOME's swap guard) follow the unsaved ones.
//   - UNLOAD (LIVE SAMPLING) takes the live take off its own slot: the track's sample before the take comes back (the
//     take's file stays in Recordings/); a sample that has replaced the take since stays where it is.
//   - OPEN / CREATE NEW wait for all unsaved live takes and pending recordings;
//     a new project forgets the other takes (they are in Recordings/ already) and the live take.
#include "app/views/track/TrackShared.h"

#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/SampleHost.h"
#include "base/ZeroCrossing.h"
#include "base/rt/CaptureHub.h"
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
#include "gui/screens/sampling/SamplingView.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
// Take sequence numbers only grow: a is newer than b (wrap-safe).
bool newer(std::uint32_t a, std::uint32_t b) noexcept { return static_cast<std::int32_t>(a - b) > 0; }
// Ring length: the longest take plus room for PRE-ROLL, the input latency, a live take's margins (a beat either side:
// 2 × 4 s for a 64 s take at 15 BPM, the longest window with them) and the frames that come in until it is built.
constexpr double kRingSeconds = engine::taps::kMaxTakeSeconds + 16.0;
// LIVE SAMPLING's REC LENGTH (bars, live.length: 1/4 BAR … 8 BARS) → the LiveSampler's length index (1 … 32 beats).
constexpr std::array<int, 6> kLiveLengthIndex {2, 3, 4, 5, 6, 7};

struct Take
{
    int scene = 0, track = 0;
    fs::path file;
    model::Playback playback; // the track before the take (DISCARD)
    model::SliceSettings slices;
    bool live = false;
    std::string sample; // the take's sample id once it is on its track ("" = not yet)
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

struct SamplingPart : std::enable_shared_from_this<SamplingPart>
{
    explicit SamplingPart(Shared& s) : sh(s) {}
    ~SamplingPart()
    {
        if (hub != nullptr)
            hub->release();
    }
    SamplingPart(const SamplingPart&) = delete;
    SamplingPart& operator= (const SamplingPart&) = delete;

    Shared& sh;
    cap::CaptureHub* hub = nullptr; // our reference (the engine's slot holds its own)
    bool installed = false, projectResetPending = false;
    std::bitset<gui::screens::kSamplingSettings> pendingSettings;
    bool disarmPending = false, closePending = false, openPending = false;
    bool screenPending = false, monitorPending = false;
    std::array<float, gui::screens::kSamplingSettings> settings = gui::screens::kSamplingDefaults;
    std::uint32_t builtSeq = 0, builtLiveSeq = 0;
    std::uint32_t seenLiveSeq = 0;            // the newest finished live take noted (or forgotten: a new project)
    std::vector<cap::FinishedTake> finishedLive; // noted, waiting for their trailing beat, oldest first
    std::vector<Take> takes; // unsaved, one per (scene, track) at most
    int liveTrack = -1, liveScene = 0;
    bool liveUnsaved = false;
    bool normalizing = false, refreshLiveLoop = false;
    bool editing = false;
    std::string liveSample;       // the live take's sample id once on its track ("" = not yet)
    std::vector<LiveVersion> liveVersions;
    std::vector<OverdubLayer> overdubLayers;
    std::uint32_t builtOverdubSeq = 0;
    std::uint64_t overdubTicket = 0;
    bool overdubBuilding = false;
    std::int64_t liveLength = 0, liveMargin = 0;
    double liveBpm = 0.0; // the live take's tempo (its sidecar's, and its versions')
    model::Playback livePlayback; // its track before the take (UNLOAD)
    model::SliceSettings liveSlices;
    bool armRequested = false; // LIVE ARM sent, not yet echoed by the engine nor shown in its state
    int armScene = 0, armTrack = 0;
    // The request's id (1 … 2^24 − 1, exact in the message's float). The engine echoes it (liveArmAck) once it has
    // the arm, also when it refuses it (a take recording, an overdub armed) or the take ran between two frames.
    std::uint32_t armId = 0;
    bool samplingOpen = false, liveOpen = false;
    gui::screens::SamplingView view;
    gui::screens::SamplingSelection selection; // SAMPLING/EDIT's, for (selectionScene, selection.track)
    int selectionScene = -1;
    std::int64_t selectionFrames = 0; // the sample's length it was made on
    const dsp::SampleBuffer* selectionBuffer = nullptr; // … and its audio (compared, never read)
    std::vector<std::string> selectionSamples;          // that sample's id, and those of the edits made from it
    bool selectionTouched = false;                      // START, END, BAR or BPM was set by hand
    double knownBpm = 0; // the sample's own tempo, from its sidecar or set here; 0 = BAR and BPM are a guess
    bool keepSelection = false; // SAMPLING/EDIT was left for CHOP, whose BACK returns to it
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
        case gui::screens::kSmpSource: return control(ControlId::SamplingSource, static_cast<float>(v));
        case gui::screens::kSmpThreshold: return control(ControlId::SamplingThreshold, static_cast<float>(v));
        case gui::screens::kSmpLength: return control(ControlId::SamplingLength, static_cast<float>(v));
        case gui::screens::kSmpQuantize: return control(ControlId::SamplingQuantize, static_cast<float>(v));
        case gui::screens::kLiveLength:
            return control(ControlId::LiveLength,
                           static_cast<float>(kLiveLengthIndex[static_cast<std::size_t>(std::clamp(v, 0, 5))]));
        case gui::screens::kLiveLoopAfterRec: return control(ControlId::LiveLoopAfterRec, 0, v != 0);
        case gui::screens::kLiveNudge: return control(ControlId::LiveNudge, static_cast<float>(v));
        case gui::screens::kLiveRetro: return control(ControlId::LiveRetro, 0, v != 0);
        default: return true; // live.track: the session's own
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
        if (! post(disarmPending, ControlId::LiveDisarm, false) || ! post(closePending, ControlId::LiveMode, false) ||
            ! post(openPending, ControlId::LiveMode, true) ||
            ! post(screenPending, ControlId::SamplingScreen, samplingOpen) ||
            ! post(monitorPending, ControlId::Monitor, samplingOpen || liveOpen))
            return false;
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
    // A take is on its way to (scene, track): SAMPLING in standby or recording, a live take armed or recording, or a
    // finished take not built yet.
    // A project change checks all slots in one pass over the audio thread's finished takes.
    bool pendingAt(int scene, int track) const
    {
        const auto matches = [scene, track](int s, int t) { return scene < 0 || (s == scene && t == track); };
        if (matches(liveScene, liveTrack) && (overdubBuilding || overdubActive()))
            return true;
        if (armRequested && matches(armScene, armTrack))
            return true;
        if (hub == nullptr)
            return false;
        const auto& st = hub->status;
        const auto rec = static_cast<cap::RecState>(st.state.load(std::memory_order_acquire));
        if ((rec == cap::RecState::Standby || rec == cap::RecState::Recording ||
             (rec == cap::RecState::Done && st.takeSeq.load(std::memory_order_relaxed) != builtSeq)) &&
            matches(st.takeScene.load(std::memory_order_relaxed), st.takeTrack.load(std::memory_order_relaxed)))
            return true;
        const auto live = static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire));
        if ((live == cap::LiveState::Armed || live == cap::LiveState::Recording) &&
            matches(st.liveScene.load(std::memory_order_relaxed), st.liveTrack.load(std::memory_order_relaxed)))
            return true;
        for (const auto& f : finishedLive)
            if (matches(f.scene, f.track))
                return true;
        for (int k = 0; k < cap::kFinishedSlots; ++k) // finished since the last frame, not noted yet
        {
            cap::FinishedTake f;
            if (! readFinishedSlot(st, k, f))
                return true; // being written at this moment, again and again: hold every slot for now
            if (newer(f.seq, seenLiveSeq) && f.length > 0 && matches(f.scene, f.track))
                return true;
        }
        return false;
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
    bool pendingAny() const { return pendingAt(-1, -1); }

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
                sh.toast("Save the take on that track first");
                return true;
            }
        }
        return false;
    }
    // Why the project may not change now ("" = it may).
    std::string projectChangeBlocked() const
    {
        const bool live = std::any_of(takes.begin(), takes.end(), [this](const Take& t) {
            return t.live && unsaved(t);
        });
        return live || pendingAny() ? std::string("Save or unload the live take before changing projects")
                                    : std::string();
    }
    // A new project: nothing recorded into the old one belongs to it.
    void projectReplaced()
    {
        selectionScene = -1;
        takes.clear();
        projectResetPending = installed;
        resetProjectIfNeeded();
        forgetLive();
        armRequested = false;
        finishedLive.clear();
        if (hub != nullptr)
        {
            builtSeq = hub->status.takeSeq.load(std::memory_order_acquire);
            builtLiveSeq = seenLiveSeq = hub->status.liveSeq.load(std::memory_order_acquire); // a running take too
        }
    }
    void forgetLive()
    {
        ++overdubTicket;
        overdubBuilding = false;
        overdubLayers.clear();
        liveTrack = -1;
        liveUnsaved = false;
        liveSample.clear();
        liveVersions.clear();
        liveLength = liveMargin = 0;
        liveBpm = 0.0;
        refreshLiveLoop = false;
    }

    fs::path recordings() const
    {
        if (sh.ctx.samples == nullptr)
            return {};
        const auto& lib = sh.ctx.samples->tracks().roots().library;
        return lib.empty() ? fs::path {} : lib / "Recordings";
    }

    fs::path freeName(const fs::path& dir, int scene, int track) const
    {
        char name[48];
        for (int n = 1;; ++n)
        {
            std::snprintf(name, sizeof name, "REC S%02d T%02d %03d.wav", scene + 1, track + 1, n);
            std::error_code ec;
            if (! fs::exists(dir / name, ec))
                return dir / name;
        }
    }

    // The take's tempo beside its file as a stock sample's ("<file>.dat": SampleAdjunctData bar, bpm, sampleNum), so
    // TIME STRETCH knows the sample's BPM, after a reopen too. False: none written (it would play at an estimate).
    static bool writeTempo(const fs::path& file, double bpm, std::int64_t frames, double rate)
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
        std::ofstream out(file.string() + ".dat", std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return static_cast<bool>(out);
    }
    // A take's file and the tempo beside it (writeTempo), gone: no sidecar is left for a later file of that name.
    static void removeTake(const fs::path& file)
    {
        std::error_code ec;
        fs::remove(file, ec);
        fs::remove(file.string() + ".dat", ec);
    }
    // `frames` frames from `fetch(at, n, l, r)` (false = lost) → a 16-bit WAV of `channels` (1: the left side) at
    // `file`, written as a part file and renamed. False = failed (nothing left behind).
    template <class Fetch>
    static bool writeWav(const fs::path& file, double rate, int channels, std::int64_t frames, Fetch&& fetch,
                         std::optional<platform::shared::WavSampleFormat> precise = {})
    {
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        auto part = file;
        part += ".part";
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
        if (ok)
            fs::rename(part, file, ec);
        if (! ok || ec)
        {
            fs::remove(part, ec);
            return false;
        }
        return true;
    }

    // Preserve the exact window and both edit margins, padding unavailable SOURCE history with silence.
    fs::path writeTake(int scene, int track, std::int64_t from, std::int64_t frames, int channels,
                       const cap::FinishedTake* live = nullptr)
    {
        const auto dir = recordings();
        if (dir.empty() || frames <= 0)
            return {};
        std::error_code ec;
        fs::create_directories(dir, ec);
        const auto file = freeName(dir, scene, track);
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
            return begin == end || hub->ring.read(pos + begin, end - begin, l + begin, r + begin);
        });
        if (ok && live != nullptr)
            writeTempo(file, static_cast<double>(live->bpm), frames, hub->sampleRate);
        return ok ? file : fs::path {};
    }

    static model::playback::RegionFrames liveRegion(std::int64_t margin, std::int64_t length, int nudge)
    {
        const auto start = margin + std::clamp<std::int64_t>(nudge, -margin, margin);
        return {start, start, length};
    }

    bool ownsLiveWindow() const
    {
        if (hub == nullptr || armRequested || hub->status.liveSeq.load() != builtLiveSeq)
            return false;
        const auto state = static_cast<cap::LiveState>(hub->status.liveState.load());
        return state != cap::LiveState::Armed && state != cap::LiveState::Recording;
    }

    // A live loop uses note locks, but pads and a reopened project use the track's stored playback region.
    void nudgeLive(int nudge, edit::Coalesce coalesce)
    {
        const bool onLiveTake = liveTrack >= 0 && ! liveSample.empty() && ownsLiveWindow() &&
                                plays(liveScene, liveTrack, liveSample);
        if (onLiveTake)
            nudge = static_cast<int>(std::clamp<std::int64_t>(nudge, -liveMargin, liveMargin));
        settings[gui::screens::kLiveNudge] = static_cast<float>(nudge);
        send(gui::screens::kLiveNudge);
        if (! onLiveTake)
            return;
        const auto r = liveRegion(liveMargin, liveLength, nudge);
        const auto& p = sh.project().scenes[static_cast<std::size_t>(liveScene)]
                            .tracks[static_cast<std::size_t>(liveTrack)].playback;
        if (p.start == r.start && p.loopStart == r.loopStart && p.length == r.length)
            return;
        const auto scope = base::Scope::ofTrack(base::SceneIndex {liveScene}, base::TrackIndex {liveTrack});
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
            liveVersions.clear();
            overdubLayers.clear();
            refreshLiveLoop = false;
            livePlayback = t.playback;
            liveSlices = t.slices;
        }
        takes.push_back(t);
        // Copy the take's own selection into the async request. Another take may finish before decoding does.
        assignFile(scene, track, file, true, false, live != nullptr ? std::optional {*live} : std::nullopt);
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
    // The tempo beside a file this screen wrote, or no sidecar: one left by an earlier file of its name would speak for it.
    static void keepTempo(const fs::path& file, double bpm, std::int64_t frames, double rate)
    {
        if (writeTempo(file, bpm, frames, rate))
            return;
        std::error_code ec;
        fs::remove(file.string() + ".dat", ec);
    }

    // A file onto a track: decode on the workers, then the model edit (one undo step). live: the LiveSampler hears
    // that take `seq` is in the slot.
    void assignFile(int scene, int track, const fs::path& file, bool resetSlices, bool keepRegion,
                    std::optional<cap::FinishedTake> live = {})
    {
        std::weak_ptr<SamplingPart> self = weak_from_this();
        sh.ctx.samples->tracks().loadFile(
            base::SceneIndex {scene}, base::TrackIndex {track}, file, base::kEngineRate,
            [self, resetSlices, keepRegion, live, file](base::SceneIndex s, base::TrackIndex tr2,
                                                             base::Result<lib::SampleHandle> r,
                                                             const lib::LoadInfo& info) {
                auto part = self.lock();
                if (! part)
                    return;
                auto* take = part->takeOf(s.value(), tr2.value());
                if (take != nullptr && take->file != file)
                    take = nullptr; // a later take of the slot
                const bool ours = live && part->builtLiveSeq == live->seq && part->liveTrack == tr2.value() &&
                                  part->liveScene == s.value();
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
                        part->forgetLive();
                    return;
                }
                domain::SampleLoad load;
                load.ref = part->sh.ctx.samples->tracks().refFor(info.file, info, &part->sh.project());
                load.frames = r.value() ? r.value()->frames : 0;
                load.resetSlices = resetSlices;
                load.keepRegion = keepRegion;
                if (live)
                {
                    const auto nudge = ours && part->ownsLiveWindow() ? part->setting(gui::screens::kLiveNudge)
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
                    take->sample = load.ref.id;
                if (ours)
                {
                    part->liveSample = load.ref.id;
                    part->liveVersions.push_back({load.ref.id, file});
                }
                if (ours)
                    part->control(ControlId::LiveTakeReady, static_cast<float>(live->seq), false, tr2.value());
            });
    }

    // ---- EDIT (SMP-009, UID-780/781): the edits act on SAMPLING/EDIT's selection.
    enum class Edit
    {
        Save,
        Normalize,
        NormalizeWhole,
        FadeIn,
        FadeOut,
        Silence,
        ZeroSnap,
        Trim,
        AutoTrim,
        Reverse
    };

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
        const auto base = recordings();
        if (base.empty() || sh.ctx.document == nullptr)
            return base;
        const auto project = safeName(sh.ctx.document->name());
        return base.parent_path() / "Samples" / "Saved" / (project.empty() ? "Untitled" : project);
    }

    std::string proposedName;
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
        std::error_code ec;
        fs::path f = dir / (stem + ".wav");
        for (int n = 2; fs::exists(f, ec); ++n)
            f = dir / (stem + " " + std::to_string(n) + ".wav");
        return f;
    }

    static double normalizationGain(const dsp::SampleBuffer& sample, int channels, std::int64_t start,
                                   std::int64_t length)
    {
        float peak = 0;
        for (int channel = 0; channel < channels; ++channel)
            for (std::int64_t i = start; i < start + length; ++i)
                peak = std::max(peak, std::abs(dsp::sampleAt(sample, channel, i)));
        return peak > 0 ? 1.0 / static_cast<double>(peak) : 0.0;
    }

    bool normalizeLive()
    {
        if (normalizing || overdubBuilding || overdubActive() || liveTrack < 0 || liveSample.empty() || sh.ctx.samples == nullptr ||
            ! plays(liveScene, liveTrack, liveSample))
            return false;

        const base::SceneIndex scene {liveScene};
        const base::TrackIndex track {liveTrack};
        auto& samples = *sh.ctx.samples;
        auto buffer = lib::SampleHandle::retain(samples.tracks().current(scene, track));
        const auto dir = recordings();
        if (! buffer || dir.empty() || liveLength <= 0 || samples.tracks().loading(scene, track))
            return false;
        const auto nudge = std::clamp<std::int64_t>(setting(gui::screens::kLiveNudge), -liveMargin, liveMargin);
        const auto start = std::min(liveMargin + nudge, buffer->frames);
        const auto end = start + std::min(liveLength, buffer->frames - start);
        const auto original = liveSample;
        const auto* ref = sh.project().sample(original);
        const auto file = freeFile(dir, safeName(ref != nullptr ? ref->name : "TAKE") + " NORM");
        enum class Output { Failed, Silent, Written };
        auto output = std::make_shared<Output>(Output::Failed);
        normalizing = true;
        samples.workers().run(
            [buffer = std::move(buffer), file, output, start, end, bpm = liveBpm] {
                const int channels = buffer->channels > 1 ? 2 : 1;
                const double gain = normalizationGain(*buffer.get(), channels, start, end - start);
                if (gain == 0)
                {
                    *output = Output::Silent;
                    return;
                }
                // Normalize the audible window, keeping its margins available for LIVE NUDGE.
                const bool written = writeWav(file, buffer->sampleRate, channels, buffer->frames,
                                    [&](std::int64_t at, int count, float* left, float* right) {
                    for (int i = 0; i < count; ++i)
                    {
                        const auto frame = at + i;
                        const double scale = frame >= start && frame < end ? gain : 1.0;
                        const auto& taken = *buffer.get();
                        left[i] = static_cast<float>(static_cast<double>(dsp::sampleAt(taken, 0, frame)) * scale);
                        right[i] =
                            static_cast<float>(static_cast<double>(dsp::sampleAt(taken, channels - 1, frame)) * scale);
                    }
                    return true;
                });
                if (written)
                {
                    *output = Output::Written;
                    writeTempo(file, bpm, buffer->frames, buffer->sampleRate); // the take's tempo, as its own file's
                }
            },
            [weak = weak_from_this(), file, output, scene, track, original] {
                const auto part = weak.lock();
                if (! part)
                    return;
                if (*output != Output::Written)
                {
                    part->normalizing = false;
                    part->sh.toast(*output == Output::Silent ? "The take is silent" : "The normalized take could not be saved");
                    return;
                }
                part->sh.ctx.samples->pool().request(
                    {file, base::kEngineRate, true},
                    [weak, file, scene, track, original](base::Result<lib::SampleHandle> loaded, const lib::LoadInfo& info) {
                        const auto owner = weak.lock();
                        if (! owner)
                            return;
                        owner->normalizing = false;
                        if (loaded && owner->liveScene == scene.value() && owner->liveTrack == track.value() &&
                            owner->liveSample == original && owner->plays(scene.value(), track.value(), original))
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
                                auto version = owner->liveVersion(load.ref.id);
                                if (version == owner->liveVersions.end())
                                {
                                    owner->liveVersions.push_back({load.ref.id, file});
                                    version = std::prev(owner->liveVersions.end());
                                }
                                else
                                {
                                    // A repeated edit after Undo can produce the same version again.
                                    removeTake(file);
                                }
                                owner->selectLiveVersion(*version);
                                owner->sh.toast("Take normalized");
                                return;
                            }
                        }
                        removeTake(file);
                        if (! loaded)
                            owner->sh.toast("The normalized take could not be loaded");
                    });
            });
        return true;
    }

    bool edit(int scene, int track, Edit op, std::string_view name = {}, bool replace = false, int thresholdDb = -48)
    {
        if (editing)
        {
            sh.toast("The last edit is still being written");
            return false;
        }
        scene &= base::kScenes - 1;
        track &= base::kTracks - 1;
        const auto dir = recordings();
        if (sh.ctx.samples != nullptr && sh.ctx.samples->tracks().loading(base::SceneIndex {scene}, base::TrackIndex {track}))
        {
            sh.toast("The last edit is still loading"); // this one would start from the audio before it
            return false;
        }
        const auto* b = sh.ctx.samples != nullptr
                            ? sh.ctx.samples->tracks().current(base::SceneIndex {scene}, base::TrackIndex {track})
                            : nullptr;
        if (dir.empty() || b == nullptr || b->frames <= 0)
        {
            sh.toast("No sample on this track");
            return false;
        }
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto chosen = selected(scene, track);
        const std::int64_t start = op == Edit::NormalizeWhole ? 0 : chosen.start;
        const std::int64_t length = op == Edit::NormalizeWhole ? b->frames : chosen.end - chosen.start;
        const int channels = b->channels > 1 ? 2 : 1;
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
        if (op == Edit::Trim)
        {
            if (start == 0 && length == b->frames)
            {
                sh.toast("The selection already covers the whole sample");
                return false;
            }
            return writeFileEdit(scene, track, lib::SampleHandle::retain(b), start, length, dir, Edit::Trim);
        }
        if (op == Edit::Reverse)
            return writeFileEdit(scene, track, lib::SampleHandle::retain(b), start, length, dir, Edit::Reverse);
        if (op == Edit::AutoTrim)
            return autoTrim(scene, track, lib::SampleHandle::retain(b), start, length, dir, thresholdDb);
        std::string stem;
        if (const auto* ref = sh.project().sample(tr.playback.sample))
            stem = safeName(! ref->name.empty() ? ref->name : fs::path(ref->path).stem().string());
        if (stem.empty())
            stem = "SAMPLE";
        if (op == Edit::Save)
        {
            const auto wanted = safeName(name);
            if (wanted.empty())
                return false;
            const auto file = freeFile(savedSelections(), wanted);
            const bool ok = writeWav(file, b->sampleRate, channels, length, [&](std::int64_t at, int n, float* l, float* r) {
                dsp::readFrames(*b, 0, start + at, n, l);
                dsp::readFrames(*b, channels > 1 ? 1 : 0, start + at, n, r);
                return true;
            });
            if (! ok)
            {
                sh.toast("The selection could not be saved");
                return false;
            }
            std::erase_if(takes, [&](const Take& t) { return t.scene == scene && t.track == track; }); // now saved
            // A change of selection after BAR must not retime the saved audio.
            keepTempo(file, knownBpm, length, b->sampleRate);
            if (replace)
                assignFile(scene, track, file, true, false);
            sh.toast("Saved " + file.filename().string());
            return true;
        }
        // NORMALIZE: leave 0.1 dB of headroom; FADE IN / OUT: a linear ramp over the selection; SILENCE: the selection
        // at zero. The whole sample is rewritten (a new file); the track keeps its region.
        double gain = op == Edit::Silence ? 0.0 : 1.0;
        if (op == Edit::Normalize || op == Edit::NormalizeWhole)
        {
            gain = 0.9885530946569389 * normalizationGain(*b, channels, start, length); // sample edit target: -0.1 dBFS
            if (gain == 0)
                return false;
        }
        const auto edge = std::min<std::int64_t>((length - 1) / 2, std::llround(b->sampleRate * 0.002));
        const auto rampAt = [&](std::int64_t i) -> double {
            if (i < start || i >= start + length)
                return 1.0;
            if (op == Edit::NormalizeWhole || op == Edit::Normalize || op == Edit::Silence)
            {
                // Where edited audio meets the original, blend the gain over up to 2 ms.
                auto distance = edge;
                if (start > 0)
                    distance = std::min(distance, i - start);
                if (start + length < b->frames)
                    distance = std::min(distance, start + length - 1 - i);
                return distance < edge ? 1.0 + (gain - 1.0) * static_cast<double>(distance) /
                                                    static_cast<double>(edge) : gain;
            }
            const double x = static_cast<double>(i - start) / static_cast<double>(std::max<std::int64_t>(1, length - 1));
            return op == Edit::FadeIn ? x : 1.0 - x;
        };
        const auto file = freeFile(dir, stem + (op == Edit::FadeIn ? " FADE IN" : op == Edit::FadeOut ? " FADE OUT"
                                              : op == Edit::Silence ? " SILENCE" : " NORM"));
        const bool ok = writeWav(file, b->sampleRate, channels, b->frames, [&](std::int64_t at, int n, float* l, float* r) {
            for (int i = 0; i < n; ++i)
            {
                const double g = rampAt(at + i);
                l[i] = static_cast<float>(static_cast<double>(dsp::sampleAt(*b, 0, at + i)) * g);
                r[i] = static_cast<float>(static_cast<double>(dsp::sampleAt(*b, channels - 1, at + i)) * g);
            }
            return true;
        });
        if (! ok)
        {
            sh.toast("The edit could not be saved");
            return false;
        }
        keepTempo(file, knownBpm, b->frames, b->sampleRate);
        std::erase_if(takes, [&](const Take& t) { return t.scene == scene && t.track == track; });
        assignFile(scene, track, file, false, true);
        return true;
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

    bool autoTrim(int scene, int track, lib::SampleHandle sample, std::int64_t start, std::int64_t length,
                  const fs::path& dir, int thresholdDb)
    {
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto playback = tr.playback;
        const auto generation = sh.bus().generation();
        struct Region { std::int64_t first = 0, last = 0; };
        auto region = std::make_shared<Region>();
        editing = true;
        sh.ctx.samples->workers().run(
            [sample, start, length, thresholdDb, region] {
                const auto& source = *sample.get();
                const auto threshold = static_cast<float>(std::pow(10.0, std::clamp(thresholdDb, -90, -12) / 20.0));
                const auto audible = [&](std::int64_t frame) {
                    return std::max(std::abs(dsp::sampleAt(source, 0, frame)),
                                    std::abs(dsp::sampleAt(source, source.channels - 1, frame))) > threshold;
                };
                auto first = start, last = start + length;
                while (first < last && ! audible(first))
                    ++first;
                while (last > first && ! audible(last - 1))
                    --last;
                if (first == last)
                    return;
                const int window = domain::slice::windowFrames(source);
                if (first > start)
                    first = std::clamp(domain::slice::nearestZeroCrossing(source, first, window), start, first);
                if (last < start + length)
                    last = std::clamp(domain::slice::nearestZeroCrossing(source, last, window), last, start + length);
                *region = {first, last};
            },
            [weak = weak_from_this(), sample, region, dir, playback, generation, scene, track, start, length] {
                const auto owner = weak.lock();
                if (! owner)
                    return;
                owner->editing = false;
                if (! owner->canApplyFileEdit(scene, track, generation, playback) || owner->sh.ctx.host == nullptr ||
                    owner->sh.ctx.host->current().id != "sampling.edit")
                    return;
                if (region->last <= region->first)
                {
                    owner->sh.toast("No audio above the trim threshold");
                    return;
                }
                if (region->first == start && region->last == start + length)
                {
                    owner->sh.toast("No quiet ends to trim");
                    return;
                }
                gui::MessageRequest request;
                request.title = "AUTO TRIM";
                request.lines.push_back("Keep frames " + std::to_string(region->first) + " through " +
                                        std::to_string(region->last - 1) + " in a new copy?");
                request.buttons = {{"CANCEL"}, {"TRIM", gui::ButtonStyle::Primary}};
                request.onResult = [weak, sample, region, dir, playback, generation, scene, track](int button) {
                    if (const auto part = weak.lock(); button == 1 && part && ! part->editing &&
                        part->canApplyFileEdit(scene, track, generation, playback))
                        part->writeFileEdit(scene, track, sample, region->first, region->last - region->first,
                                            dir, Edit::AutoTrim);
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

    bool writeFileEdit(int scene, int track, lib::SampleHandle sample, std::int64_t start, std::int64_t length,
                       const fs::path& dir, Edit op)
    {
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto playback = tr.playback;
        const auto* ref = sh.project().sample(playback.sample);
        const auto name = safeName(ref != nullptr ? ref->name : "SAMPLE");
        const bool reverse = op == Edit::Reverse;
        const auto file = freeFile(dir, (name.empty() ? "SAMPLE" : name) + std::string(reverse ? " REVERSE" : " TRIM"));
        const auto generation = sh.bus().generation();
        const auto frames = sample->frames;
        const double bpm = knownBpm;
        auto written = std::make_shared<bool>(false);
        editing = true;
        sh.ctx.samples->workers().run(
            [sample = std::move(sample), file, written, start, length, reverse, bpm] {
                const int channels = sample->channels > 1 ? 2 : 1;
                using Format = platform::shared::WavSampleFormat;
                const auto format = sample->format == dsp::SampleFormat::Int16 ? Format::Pcm16
                                  : sample->format == dsp::SampleFormat::Int24 ? Format::Pcm24 : Format::Float32;
                *written = writeWav(file, sample->sampleRate, channels, reverse ? sample->frames : length,
                                    [&](std::int64_t at, int n, float* l, float* r) {
                    if (reverse)
                        for (int i = 0; i < n; ++i)
                        {
                            const auto frame = at + i;
                            const auto source = frame >= start && frame - start < length
                                                    ? start + (length - 1 - (frame - start)) : frame;
                            l[i] = dsp::sampleAt(*sample.get(), 0, source);
                            r[i] = dsp::sampleAt(*sample.get(), channels - 1, source);
                        }
                    else
                    {
                        dsp::readFrames(*sample.get(), 0, start + at, n, l);
                        dsp::readFrames(*sample.get(), channels - 1, start + at, n, r);
                    }
                    return true;
                }, format);
                if (*written)
                    keepTempo(file, bpm, reverse ? sample->frames : length, sample->sampleRate);
            },
            [weak = weak_from_this(), written, file, scene, track, playback, generation, start, frames, reverse] {
                const auto part = weak.lock();
                if (! part)
                    return;
                if (! *written)
                {
                    part->editing = false;
                    part->sh.toast("The edited sample could not be saved");
                    return;
                }
                part->sh.ctx.samples->pool().request({file, base::kEngineRate, true},
                    [weak, file, scene, track, playback, generation, start, frames, reverse](base::Result<lib::SampleHandle> loaded,
                                                                                   const lib::LoadInfo& info) {
                        const auto owner = weak.lock();
                        if (! owner)
                            return;
                        owner->editing = false;
                        if (loaded && owner->canApplyFileEdit(scene, track, generation, playback))
                        {
                            domain::SampleLoad load;
                            load.ref = owner->sh.ctx.samples->tracks().refFor(file, info, &owner->sh.project());
                            load.frames = loaded.value()->frames;
                            load.keepRegion = reverse;
                            if (reverse)
                                owner->editedInto(scene, track, load.ref.id);
                            const domain::TrackSampleLoad item {track, load, {}};
                            const bool applied = reverse
                                ? domain::assignTrackSamples(owner->sh.bus(), scene, {&item, 1}, "REVERSE SELECTION")
                                : domain::assignTrimmedSample(owner->sh.bus(), scene, track, load, start, frames);
                            if (applied)
                            {
                                std::erase_if(owner->takes, [&](const Take& t) { return t.scene == scene && t.track == track; });
                                owner->sh.toast(reverse ? "Reverse saved to Recordings/" : "Trim saved to Recordings/");
                                return;
                            }
                        }
                        owner->sh.toast("Edit saved to Recordings/. Load the copy from BROWSE.");
                    });
            });
        return true;
    }

    std::vector<LiveVersion>::iterator liveVersion(const std::string& id)
    {
        return std::find_if(liveVersions.begin(), liveVersions.end(),
                            [&](const LiveVersion& version) { return version.sample == id; });
    }

    void selectLiveVersion(const LiveVersion& version)
    {
        liveSample = version.sample;
        refreshLiveLoop = true;
        if (auto* take = takeOf(liveScene, liveTrack))
        {
            take->file = version.file;
            take->sample = version.sample;
        }
    }

    bool overdubActive() const noexcept
    {
        if (hub == nullptr)
            return false;
        const auto state = static_cast<cap::OverdubState>(hub->status.overdubState.load(std::memory_order_acquire));
        return state == cap::OverdubState::Armed || state == cap::OverdubState::Recording;
    }

    bool canOverdub() const
    {
        return hub != nullptr && liveOpen && sh.ctx.engine != nullptr && sh.ctx.engine->feed().playing &&
               liveTrack >= 0 && sh.scene() == liveScene && ! liveSample.empty() && ! normalizing && ! editing &&
               ! overdubBuilding && plays(liveScene, liveTrack, liveSample) &&
               static_cast<cap::LiveState>(hub->status.liveState.load(std::memory_order_acquire)) ==
                   cap::LiveState::Looping &&
               hub->status.liveStretched.load(std::memory_order_relaxed) == 0; // the loop as recorded (take frames)
    }

    bool toggleOverdub()
    {
        if (overdubActive())
        {
            control(ControlId::LiveOverdub, 0, false, liveScene, liveTrack);
            return true;
        }
        if (! canOverdub())
            return false;
        if (engine::taps::isResample(static_cast<engine::taps::Source>(setting(gui::screens::kSmpSource))))
        {
            sh.toast("Select an input for OVERDUB. Resampling would record the playing take again.");
            return false;
        }
        return bridge() != nullptr && bridge()->control(ControlId::LiveOverdub, 0, true, liveScene, liveTrack);
    }

    auto previousLayer()
    {
        return std::find_if(overdubLayers.rbegin(), overdubLayers.rend(),
                            [&](const OverdubLayer& layer) { return layer.result == liveSample; });
    }

    bool undoLayer()
    {
        if (liveTrack < 0 || overdubBuilding || overdubActive() || normalizing || ! plays(liveScene, liveTrack, liveSample))
            return false;
        const auto layer = previousLayer();
        if (layer == overdubLayers.rend())
            return false;
        const auto* ref = sh.project().sample(layer->previous);
        const auto version = liveVersion(layer->previous);
        if (ref == nullptr || version == liveVersions.end() || sh.ctx.samples == nullptr)
            return false;
        const auto& tracks = sh.ctx.samples->tracks();
        const auto* sample = tracks.current(base::SceneIndex{liveScene}, base::TrackIndex{liveTrack});
        if (sample == nullptr)
            return false;
        domain::SampleLoad load;
        load.ref = *ref;
        load.frames = sample->frames;
        load.keepRegion = true;
        const domain::TrackSampleLoad item {liveTrack, load, {}};
        sh.ctx.samples->keepLiveVoiceFor(liveScene, liveTrack, load.ref.path);
        if (! domain::assignTrackSamples(sh.bus(), liveScene, {&item, 1}, "UNDO OVERDUB LAYER"))
        {
            sh.ctx.samples->keepLiveVoiceFor(-1, -1, {});
            return false;
        }
        selectLiveVersion(*version);
        return true;
    }

    void buildOverdub(std::int64_t captureStart, std::int32_t nudge, int channels)
    {
        if (captureStart < 0 || liveTrack < 0 || liveLength <= 0 || sh.ctx.samples == nullptr ||
            overdubBuilding || ! plays(liveScene, liveTrack, liveSample))
            return;
        auto& samples = *sh.ctx.samples;
        const base::SceneIndex scene {liveScene};
        const base::TrackIndex track {liveTrack};
        auto sample = lib::SampleHandle::retain(samples.tracks().current(scene, track));
        const auto dir = recordings();
        const auto start = liveMargin + nudge;
        if (! sample || start < 0 || liveLength > sample->frames - start || dir.empty())
            return;
        const auto original = liveSample;
        const auto file = freeFile(dir, "LIVE OVERDUB");
        const auto length = liveLength;
        const auto generation = sh.bus().generation();
        const auto ticket = ++overdubTicket;
        enum class Result { Failed, Silent, Written };
        auto result = std::make_shared<Result>(Result::Failed);
        overdubBuilding = true;
        hub->retain();
        std::shared_ptr<const cap::CaptureHub> capture(hub, [](const cap::CaptureHub* held) { held->release(); });
        samples.workers().run(
            [capture, sample, file, result, captureStart, start, length, channels, bpm = liveBpm] {
                const auto& base = *sample.get();
                const auto outChannels = std::max(channels, static_cast<int>(base.channels));
                bool audible = false;
                const auto edge = std::max<std::int64_t>(
                    1, std::min<std::int64_t>(length / 2, std::llround(base.sampleRate * 0.002)));
                const auto written = writeWav(file, base.sampleRate, outChannels, base.frames,
                    [&](std::int64_t at, int n, float* l, float* r) {
                        const auto first = std::max(at, start), last = std::min(at + n, start + length);
                        if (first < last && ! capture->ring.read(captureStart + first - start, static_cast<int>(last - first),
                                                                 l + (first - at), r + (first - at)))
                            return false;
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
                if (written && ! audible)
                {
                    removeTake(file);
                    *result = Result::Silent;
                }
                else if (written)
                {
                    *result = Result::Written;
                    writeTempo(file, bpm, base.frames, base.sampleRate); // the take's tempo, as its own file's
                }
            },
            [weak = weak_from_this(), result, file, scene, track, original, ticket, generation] {
                const auto owner = weak.lock();
                if (! owner || owner->overdubTicket != ticket)
                {
                    removeTake(file);
                    return;
                }
                if (*result != Result::Written)
                {
                    owner->overdubBuilding = false;
                    owner->sh.toast(*result == Result::Silent ? "The overdub was silent" : "Overdub capture could not be saved");
                    return;
                }
                owner->sh.ctx.samples->pool().request({file, base::kEngineRate, true},
                    [weak, file, scene, track, original, ticket, generation](base::Result<lib::SampleHandle> loaded,
                                                                            const lib::LoadInfo& info) {
                        const auto part = weak.lock();
                        if (part && part->overdubTicket == ticket)
                        {
                            part->overdubBuilding = false;
                            if (loaded && part->sh.bus().generation() == generation &&
                                part->liveScene == scene.value() && part->liveTrack == track.value() &&
                                part->liveSample == original && part->plays(scene.value(), track.value(), original))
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
                                    if (part->overdubLayers.size() >= kLayers)
                                        part->overdubLayers.erase(part->overdubLayers.begin());
                                    part->overdubLayers.push_back({original, load.ref.id});
                                    part->liveVersions.push_back({load.ref.id, file});
                                    if (part->takeOf(scene.value(), track.value()) == nullptr)
                                        part->takes.push_back({scene.value(), track.value(), file, part->livePlayback,
                                                               part->liveSlices, true, load.ref.id});
                                    part->liveUnsaved = true;
                                    part->selectLiveVersion(part->liveVersions.back());
                                    part->sh.toast("Overdub added");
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
        if (hub != nullptr && ! installed)
            installHub();
        flushControls();
        // The SOURCE's channels of the external interface are converted whatever THRU tracks use (the ring, the
        // monitor and the meters read them, PRE-ROLL and LIVE SAMPLING need their past).
        if (auto* ext = sh.ctx.extAudio)
            ext->setExtraInputs(ExtAudioHost::usbInputsOf(setting(gui::screens::kSmpSource)));
        // The live take off its track (another sample there now): no more loop triggers of it.
        if (liveTrack >= 0 && ! liveSample.empty() && ! plays(liveScene, liveTrack, liveSample))
        {
            const auto& id = sh.project().scenes[static_cast<std::size_t>(liveScene)]
                                 .tracks[static_cast<std::size_t>(liveTrack)].playback.sample;
            if (const auto version = liveVersion(id); version != liveVersions.end())
                selectLiveVersion(*version);
            else
            {
                control(ControlId::LiveUnload, 0, false, liveTrack);
                forgetLive();
            }
        }
        if (refreshLiveLoop && liveTrack >= 0 && sh.ctx.samples != nullptr)
        {
            const base::SceneIndex scene {liveScene};
            const base::TrackIndex track {liveTrack};
            const auto& tracks = sh.ctx.samples->tracks();
            const auto* ref = sh.project().sample(liveSample);
            // Installing another sample fades the playing head. Restart the live loop after its new buffer arrives.
            if (ref != nullptr && ! tracks.loading(scene, track) && tracks.current(scene, track) != nullptr &&
                tracks.path(scene, track) == ref->path)
            {
                refreshLiveLoop = false;
                control(ControlId::LiveTakeReady, static_cast<float>(builtLiveSeq), true, liveTrack);
            }
        }
        if (auto* host = sh.ctx.host) // the tiles' UNSAVED TAKE badge, HOME's swap guard
        {
            auto& tiles = host->state().tracks;
            const int scene = sh.scene();
            for (int t = 0; t < base::kTracks; ++t)
                tiles[static_cast<std::size_t>(t)].unsavedTake = unsavedAt(scene, t);
        }
        if (hub == nullptr)
            return;
        if (armRequested)
        {
            // The engine has the arm once its status echoes the request (taken: the state names the slot from then
            // on; refused: nothing is coming) or names the slot. The echo is stored after the state: read it first.
            const auto& as = hub->status;
            const bool echoed = as.liveArmAck.load(std::memory_order_acquire) == armId;
            const auto live = static_cast<cap::LiveState>(as.liveState.load(std::memory_order_acquire));
            armRequested = ! (echoed || ((live == cap::LiveState::Armed || live == cap::LiveState::Recording) &&
                                         as.liveScene.load(std::memory_order_relaxed) == armScene &&
                                         as.liveTrack.load(std::memory_order_relaxed) == armTrack));
        }
        // Undo and redo of NUDGE change the model without a knob command. Keep the current loop's locks
        // aligned, without touching a new arm or a manually edited region of a different length.
        if (liveTrack >= 0 && ! liveSample.empty() && ownsLiveWindow())
        {
            const auto& p = sh.project().scenes[static_cast<std::size_t>(liveScene)]
                                .tracks[static_cast<std::size_t>(liveTrack)].playback;
            if (p.start == p.loopStart && p.length == liveLength && p.start >= 0 && p.start <= 2 * liveMargin &&
                p.start != liveRegion(liveMargin, liveLength, setting(gui::screens::kLiveNudge)).start)
            {
                settings[gui::screens::kLiveNudge] = static_cast<float>(p.start - liveMargin);
                send(gui::screens::kLiveNudge);
            }
        }
        const auto& st = hub->status;
        const std::int64_t head = hub->ring.head();
        if (overdubActive() && sh.scene() != liveScene)
            control(ControlId::LiveOverdub, 0, false, liveScene, liveTrack);
        if (static_cast<cap::OverdubState>(st.overdubState.load(std::memory_order_acquire)) == cap::OverdubState::Done)
        {
            const auto pass = st.overdubSeq.load(std::memory_order_relaxed);
            if (pass != builtOverdubSeq)
            {
                builtOverdubSeq = pass;
                buildOverdub(st.overdubStart.load(std::memory_order_relaxed),
                             st.overdubNudge.load(std::memory_order_relaxed),
                             st.overdubChannels.load(std::memory_order_relaxed));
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
                if (const auto file = writeTake(scene, track, start, end - start, channels); ! file.empty())
                    loadTake(scene, track, file);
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
            // Every slot whose take is newer than the last noted, oldest first. A slot being written now holds the
            // newest take, so the next frame notes it after these.
            std::array<cap::FinishedTake, cap::kFinishedSlots> found {};
            int n = 0;
            for (int k = 0; k < cap::kFinishedSlots; ++k)
                if (cap::FinishedTake f; readFinishedSlot(st, k, f) && newer(f.seq, seenLiveSeq))
                {
                    // Into place, oldest first: at most four records (std::sort's 16-element insertion pass trips
                    // GCC 13's -Warray-bounds on this array in the release build).
                    auto at = static_cast<std::size_t>(n++);
                    for (; at > 0 && f.seq - seenLiveSeq < found[at - 1].seq - seenLiveSeq; --at)
                        found[at] = found[at - 1];
                    found[at] = f;
                }
            for (int k = 0; k < n; ++k)
                if (found[static_cast<std::size_t>(k)].length > 0)
                    finishedLive.push_back(found[static_cast<std::size_t>(k)]);
            if (n > 0)
                seenLiveSeq = found[static_cast<std::size_t>(n - 1)].seq;
        }
        while (! finishedLive.empty() &&
               head >= finishedLive.front().start + finishedLive.front().length + finishedLive.front().margin)
        {
            const auto f = finishedLive.front();
            finishedLive.erase(finishedLive.begin());
            const std::int64_t margin = f.margin;
            const auto from = f.start - margin;
            const auto to = f.start + f.length + margin;
            builtLiveSeq = f.seq;
            const int scene = f.scene & (base::kScenes - 1);
            const int track = f.track & (base::kTracks - 1);
            const int channels = f.channels == 1 ? 1 : 2; // the source when the take finished
            if (const auto file = writeTake(scene, track, from, to - from, channels, &f); ! file.empty())
            {
                liveTrack = track;
                liveScene = scene;
                liveUnsaved = true;
                liveLength = f.length;
                liveMargin = margin;
                liveBpm = static_cast<double>(f.bpm);
                liveSample.clear();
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
        view.otherLiveUnsaved = false;
        for (const auto& t : takes)
        {
            if (t.scene == scene && unsaved(t))
                view.unsaved |= 1u << t.track;
            if (t.live && ! t.sample.empty() && (t.scene != scene || t.track != liveTrack || t.scene != liveScene) &&
                unsaved(t))
                view.otherLiveUnsaved = true;
        }
        view.liveTrack = liveScene == scene ? liveTrack : -1;
        view.liveUnsaved = liveUnsaved && view.liveTrack >= 0;
        view.liveCanNormalize = view.liveTrack >= 0 && ! liveSample.empty() && ! normalizing && ! overdubBuilding &&
                                ! overdubActive();
        view.liveCanOverdub = canOverdub();
        view.overdubActive = overdubActive();
        view.overdubBuilding = overdubBuilding;
        view.liveCanUndoLayer = ! overdubBuilding && ! view.overdubActive && previousLayer() != overdubLayers.rend();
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

    bool discard(int track, int scene)
    {
        auto* t = takeOf(scene & (base::kScenes - 1), track & (base::kTracks - 1));
        if (t == nullptr || ! unsaved(*t)) // another sample has replaced it: that one stays
            return false;
        const Take take = *t;
        std::erase_if(takes, [&](const Take& o) { return o.scene == take.scene && o.track == take.track; });
        domain::restoreSample(sh.bus(), take.scene, take.track, take.playback, take.slices, "DISCARD RECORDING");
        if (take.sample.empty() || ! playsAnywhere(take.sample)) // SELECTION TO PAD and CHOP put a take's parts on other tracks
            removeTake(take.file);
        if (take.live && liveTrack == take.track && liveScene == take.scene)
        {
            control(ControlId::LiveUnload, 0, false, take.track);
            forgetLive();
        }
        return true;
    }
};
} // namespace

void registerSampling(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SamplingPart>(sh);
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
    sh.ctx.projectChangeBlocked = [self] {
        const auto p = self.lock();
        return p ? p->projectChangeBlocked() : std::string();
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
        if (! part->ready())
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
    // The leave question's SAVE…: the take is already in Recordings/ — it stays on the track, no longer unsaved.
    r.addCommand("sampling.keep", [part](const gui::UiCommand& c) {
        const int track = c.a & (base::kTracks - 1), scene = c.b & (base::kScenes - 1);
        if (part->takeOf(scene, track) == nullptr)
            return false;
        if (scene == part->liveScene && track == part->liveTrack)
            part->liveUnsaved = false;
        std::erase_if(part->takes, [&](const Take& t) { return t.scene == scene && t.track == track; });
        part->sh.toast("Saved to Recordings/");
        return true;
    });
    // EDIT (sampling.editList): a = track, b = scene. SAVE SELECTION: the name rides on the id, c = 1 SAVE & REPLACE.
    r.addCommand("sampling.normalize", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::Normalize);
    });
    r.addCommand("sampling.normalizeWhole", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::NormalizeWhole);
    });
    r.addCommand("sampling.zeroSnap", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::ZeroSnap);
    });
    r.addCommand("sampling.trim", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::Trim);
    });
    r.addCommand("sampling.autoTrim", [part](const gui::UiCommand& c) {
        if (part->sh.ctx.host == nullptr || part->editing)
            return false;
        static constexpr gui::ColumnSpec kThreshold {.label = "THRESHOLD (dB)", .kind = gui::ColumnSpec::Kind::Integer,
                                                      .minValue = -90, .maxValue = -12};
        gui::SettingRequest request;
        request.title = "AUTO TRIM";
        request.rows.push_back({"THRESHOLD (dB)", {}, 0, &kThreshold, -48.0f});
        request.onCommit = [part, scene = c.b, track = c.a](int, int, float db) {
            part->edit(scene, track, SamplingPart::Edit::AutoTrim, {}, false, static_cast<int>(db));
        };
        part->sh.ctx.host->showSetting(std::move(request));
        return true;
    });
    r.addCommand("sampling.reverse", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::Reverse);
    });
    r.addCommand("sampling.fadeIn", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::FadeIn);
    });
    r.addCommand("sampling.fadeOut", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::FadeOut);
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
        return part->edit(c.b, c.a, SamplingPart::Edit::Silence);
    });
    r.addCommand("sampling.toPad", [part](const gui::UiCommand& c) { return part->toPad(c.b, c.a, c.c); });
    r.addCommand("sampling.saveSelection.", [part](const gui::UiCommand& c) {
        const auto name = c.id.substr(std::string_view("sampling.saveSelection.").size());
        return part->edit(c.b, c.a, SamplingPart::Edit::Save, name, c.c == 1);
    });
    r.addCommand("sampling.set", [part](const gui::UiCommand& c) {
        if (c.a < 0 || c.a >= gui::screens::kSamplingSettings)
            return false;
        if (c.a == gui::screens::kLiveNudge)
        {
            part->nudgeLive(c.b, edit::Coalesce::Yes);
            return true;
        }
        part->settings[static_cast<std::size_t>(c.a)] = static_cast<float>(c.b);
        part->send(static_cast<SamplingSetting>(c.a));
        if (c.a == gui::screens::kLiveRetro)
            part->retroRing();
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
                part->armRequested = false;
        }
        part->monitorPending = true;
        part->flushControls();
        part->retroRing();
        if (part->liveOpen)
            part->enableMeter();
        return true;
    });
    r.addCommand("live.arm", [part](const gui::UiCommand& c) {
        if (part->overdubActive() || part->overdubBuilding || ! part->ready())
            return false;
        const std::uint32_t id = part->armId % 0xFFFFFFu + 1u;
        if (! part->control(ControlId::LiveArm, static_cast<float>(id), false, c.a & (base::kScenes - 1),
                            c.b & (base::kTracks - 1)))
            return false; // the engine's queue is full: nothing armed, so no echo would ever free a held slot
        part->armId = id;
        part->armRequested = true;
        part->armScene = c.a & (base::kScenes - 1);
        part->armTrack = c.b & (base::kTracks - 1);
        return true;
    });
    r.addCommand("live.disarm", [part](const gui::UiCommand&) {
        part->disarmPending = true;
        part->flushControls();
        if (part->bridge() == nullptr)
            part->armRequested = false;
        return true;
    });
    r.addCommand("live.nudge", [part](const gui::UiCommand& c) {
        // A direct position is a complete edit. Only successive knob ticks form a gesture.
        part->nudgeLive(c.a, edit::Coalesce::No);
        return true;
    });
    // UNLOAD: the live take off its own slot (the header), whatever scene and track the screen names.
    r.addCommand("live.unload", [part](const gui::UiCommand&) {
        if (part->liveTrack < 0)
            return false;
        const int scene = part->liveScene, track = part->liveTrack;
        part->control(ControlId::LiveUnload, 0, false, track);
        const bool onTrack = ! part->liveSample.empty() && part->plays(scene, track, part->liveSample);
        std::erase_if(part->takes, [&](const Take& t) { return t.live && t.scene == scene && t.track == track; });
        part->forgetLive();
        if (onTrack)
            domain::restoreSample(part->sh.bus(), scene, track, part->livePlayback, part->liveSlices,
                                  "UNLOAD TAKE");
        return true;
    });
    r.addCommand("live.normalize", [part](const gui::UiCommand&) { return part->normalizeLive(); });
    r.addCommand("live.overdub", [part](const gui::UiCommand&) { return part->toggleOverdub(); });
    r.addCommand("live.undoLayer", [part](const gui::UiCommand&) { return part->undoLayer(); });
    r.addCommand("live.saveAll", [part](const gui::UiCommand&) {
        const auto saved = std::erase_if(part->takes, [&](const Take& t) {
            return t.live && ! t.sample.empty() && part->unsaved(t);
        });
        if (saved == 0)
            return false;
        if (part->takeOf(part->liveScene, part->liveTrack) == nullptr)
            part->liveUnsaved = false;
        part->sh.toast("Live takes saved to Recordings/");
        return true;
    });
    r.addCommand("live.save", [part](const gui::UiCommand&) {
        if (part->liveTrack < 0 || part->liveSample.empty())
            return false;
        // The take is already in Recordings/ (every live take is written there): it is no longer unsaved.
        std::erase_if(part->takes, [&](const Take& t) {
            return t.live && t.scene == part->liveScene && t.track == part->liveTrack;
        });
        part->liveUnsaved = false;
        part->sh.toast("Saved to Recordings/");
        return true;
    });
}
} // namespace app::track
