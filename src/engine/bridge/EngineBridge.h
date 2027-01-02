// The engine's message-thread API (plan §4.4, §5.1 step 1, §7.2): typed messages, live notes and object swaps into
// the engine; retired objects back out to be freed off the audio thread.
//
//   message thread (one producer)  post(EngineMsg) · setParam · transport · install(kind, scene, index, unique_ptr)
//                                  · installSample(scene, track, buffer) · collect()
//   any thread                     postNote(LiveNote)       (pads, MIDI readers: the MPSC trigger queue)
//   audio thread                   drain(engine)            (step 1, through the engine's drain hook)
//
// Order: messages are applied in post order. A message the engine cannot take this block (the retire queue is full,
// the router's live share is full) stays first in line for the next block, so later messages never overtake it.
// Per block at most kMaxPerBlock messages are applied (the rest wait: a project open of 16 scene images and 256
// patterns spreads over a few blocks instead of one long block).
//
// Ownership: an installed object belongs to the engine until it is replaced; the replaced one goes to the retire
// queue with its destroy function and is freed by collect() ≥ 2 blocks after the swap. Samples are refcounted: the
// poster retains the buffer, the engine adopts that reference and releases the one it replaces (the pool frees at
// refs 0). The destructor (engine stopped) frees everything still held, queued or retired.
#pragma once

#include "base/rt/MpscQueue.h"
#include "base/rt/RetireQueue.h"
#include "base/rt/SpscQueue.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/fx/FxSlotState.h"
#include "engine/midi_rt/PerformanceMidi.h"
#include "engine/notes/NoteRouter.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

namespace dsp
{
struct SampleBuffer;
}

namespace engine
{
class Engine;
}

namespace engine::voice
{
struct Audition;
}
namespace engine::bridge
{
struct TrackExchange;
void destroyTrackExchange(const void* object) noexcept;

class EngineBridge
{
public:
    static constexpr std::size_t kMsgCapacity = 4096;
    static constexpr std::size_t kNoteCapacity = 256;
    static constexpr std::size_t kRetireCapacity = 1024;
    static constexpr int kMaxPerBlock = 512;

    // Message thread, engine not running: wires the engine's drain hook to this bridge.
    explicit EngineBridge(Engine& engine) noexcept;
    ~EngineBridge(); // engine stopped: frees what is held, queued and retired; unhooks the drain
    EngineBridge(const EngineBridge&) = delete;
    EngineBridge& operator= (const EngineBridge&) = delete;

    // ---- message thread (single producer) ----
    bool post(const EngineMsg& m) noexcept;
    // A producer retaining its own pending value can defer a control without reporting
    // a lost message. Leave the project-program end marker's reserved slot alone.
    bool roomForControl() const noexcept
    {
        return msgs_.sizeApprox() < msgs_.capacity() - (postingProjectPrograms_ ? 1u : 0u);
    }
    // Reserve room for the end message so a partially queued load cannot leave bank/program output suspended.
    bool beginProjectPrograms() noexcept;
    bool finishProjectPrograms(int scene, int pattern, bool perPattern) noexcept;
    bool setParam(params::ParamId id, base::Scope scope, float value) noexcept
    {
        return post(ParamMsg {id, scope, value});
    }
    bool transport(TransportCmd::Kind k, double value = 0.0) noexcept { return post(TransportCmd {k, value}); }
    // Like a physical control, only the latest position matters. Release cannot fail on a full queue.
    void trackPad(midi_rt::TrackPad pad) noexcept { trackPad_.store(pad, std::memory_order_relaxed); }
    bool control(ControlId id, float value, bool flag = false, int a = 0, int b = 0) noexcept
    {
        return post(ControlMsg {id, static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b), flag, value});
    }
    // Hands `object` to the engine (scene / index as InstallKind says). False = the queue is full (the object is
    // freed here: it never reached the audio thread).
    template <class T>
    bool install(InstallKind kind, int scene, int index, std::unique_ptr<T> object) noexcept
    {
        auto destroy = [](const void* p) noexcept {
            delete static_cast<const T*>(p); // rt-ok: message thread (collect)
        };
        return installRaw(kind, scene, index, object.release(), destroy);
    }
    // Refcounted objects (a CaptureHub: destroy = its release).
    bool installRaw(InstallKind kind, int scene, int index, const void* object, void (*destroy)(const void*) noexcept) noexcept;
    // A sample for (scene, track): retained here, adopted by the engine (null = clear the slot).
    bool installSample(int scene, int track, const dsp::SampleBuffer* buffer, bool keepVoice = false,
                       float sampleBpm = 0.0f) noexcept;
    // Tracks `a` and `b` of `scene` exchanged (bridge/TrackExchange.h; the bundle's scene names the scene). False =
    // the queue is full (the bundle is freed here).
    bool installTrackExchange(std::unique_ptr<TrackExchange> exchange) noexcept;
    // The BROWSE preview (LIB-011): plays `buffer` once from its start (retained here; null = fade out and stop).
    bool installPreview(const dsp::SampleBuffer* buffer) noexcept;
    // A stretch of a loaded sample through the preview voice (the buffer is retained here until the engine is done).
    bool installAudition(const voice::Audition& audition);
    // Frees what the engine retired ≥ 2 blocks ago (and services the FX instances, D7). Returns the number freed.
    std::size_t collect();
    // D7: an instance of `type` for FX `slot` unless the slot holds one or one is on its way. False = not sent.
    // Initial values, if available, are consumed here only. Activation still replays the live slot.
    bool prefetchFx(int slot, int type, std::span<const float> initial = {});
    // D7: prefetchFx for every slot of a scene's FX (before its install or a switch to it). Returns the number sent.
    int prefetchFxScene(const fxbank::FxSlotState& scene);
    // DRUM MACHINE: the players these tracks need, before the kit, image or track exchange that uses them is posted.
    void makeDrumMachines(std::uint16_t tracks);
    std::uint16_t drumMachines() const noexcept; // the tracks that have one
    // D7: posts the instances the slots wait for, and the RING spares the insert slots ask for (fx/FxProcessor.h
    // spareWanted). Returns the number posted (collect() calls it).
    int serviceFx();

    // ---- any thread ----
    bool postNote(const notes::LiveNote& n) noexcept;

    // ---- audio thread (step 1) ----
    void drain(Engine& engine) noexcept;

    // ---- stats (any thread, relaxed) ----
    std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }    // post() full
    std::uint64_t applied() const noexcept { return applied_.load(std::memory_order_relaxed); }    // messages
    std::uint64_t deferred() const noexcept { return deferred_.load(std::memory_order_relaxed); }  // kept for later
    std::uint64_t ignored() const noexcept { return ignored_.load(std::memory_order_relaxed); }    // no engine effect
    std::uint64_t engineBlock() const noexcept { return block_.load(std::memory_order_acquire); }
    // Last block that consumed the entire control/install queue, including any deferred message.
    std::uint64_t drainedBlock() const noexcept { return drainedBlock_.load(std::memory_order_acquire); }
    // The most messages applied in one block (one kept for the next block is not counted), the engine block (its
    // blocks() then) of the last block that applied that many, and the blocks that applied kMaxPerBlock, the limit
    // (more may have waited). They start in the block after the first block that finds the queue empty (budget
    // left and nothing held): messages applied up to then (what was sent before the engine's first blocks, and
    // anything sent while that drains) are left out, and what is sent later (a start-up's samples as they load
    // included) is counted. countedFromBlock() is that first counted block, -1 until a block finds the queue empty.
    std::int64_t countedFromBlock() const noexcept { return countedFrom_.load(std::memory_order_relaxed); }
    std::uint32_t mostInOneBlock() const noexcept { return mostInOneBlock_.load(std::memory_order_relaxed); }
    std::uint64_t mostAtBlock() const noexcept { return mostAtBlock_.load(std::memory_order_relaxed); }
    std::uint64_t blocksAtLimit() const noexcept { return blocksAtLimit_.load(std::memory_order_relaxed); }

private:
    struct Held
    {
        const void* object = nullptr;
        void (*destroy)(const void*) noexcept = nullptr;
    };

    // Audio thread: true = handled (or dropped as invalid); false = retry next block.
    bool apply(Engine& e, const EngineMsg& m) noexcept;
    bool applyInstall(Engine& e, const InstallMsg& m) noexcept;
    bool applyTrackExchange(Engine& e, const InstallMsg& m) noexcept; // bridge/TrackExchange.h
    void applyControl(Engine& e, const ControlMsg& m) noexcept;
    void applySwitch(Engine& e, const SwitchMsg& m) noexcept;
    void applyFx(Engine& e, const FxMsg& m) noexcept;
    bool swapHeld(Held& slot, const InstallMsg& m) noexcept; // retires the old object; false = retire queue full
    bool postInstall(const InstallMsg& m) noexcept;
    static void freeMsg(const EngineMsg& m) noexcept;        // an install that never reached the engine

    Engine& engine_;
    base::rt::SpscQueue<EngineMsg, kMsgCapacity> msgs_;
    base::rt::MpscQueue<notes::LiveNote, kNoteCapacity> notes_;
    base::rt::RetireQueue<kRetireCapacity> retired_;

    // Audio-thread side.
    EngineMsg pending_ {};
    bool hasPending_ = false;
    notes::LiveNote pendingNote_ {};
    bool hasPendingNote_ = false;
    bool counting_ = false; // the queue has emptied once: mostInOneBlock and blocksAtLimit count from the next block
    std::array<std::array<Held, base::kPatterns>, base::kScenes> patterns_ {};
    std::array<std::array<Held, base::kPatterns>, base::kScenes> motion_ {};
    std::array<std::array<Held, base::kTracks>, base::kScenes> slices_ {};
    std::array<std::array<Held, base::kTracks>, base::kScenes> instruments_ {};
    std::array<std::array<Held, base::kTracks>, base::kScenes> waves_ {};
    std::array<std::array<Held, fxbank::kFxSlots>, base::kScenes> fxPlugins_{};
    Held hub_ {}, chain_ {}, arrangement_ {};

    bool postingProjectPrograms_ = false; // message thread only

    // Message-thread side (D7): the last instance posted per slot, so a waiting slot is not sent one every collect().
    // The guard ends when the engine has handled the instance (adopted or refused it: fxHandled_ counts the slot's
    // instance messages in queue order, seq numbers them), so a type released and chosen again is sent at once; an
    // instance the queue refused is sent again after kFxResendBlocks.
    struct FxSent
    {
        int type = -1;
        std::uint64_t block = 0;
        std::uint64_t seq = 0;
    };
    static constexpr std::uint64_t kFxResendBlocks = 2048; // ≈ 3 s: a lost instance (queue full) is sent again
    static constexpr std::uint64_t kFxNeverHandled = ~std::uint64_t {0};
    std::array<FxSent, fxbank::kFxSlots> fxSent_ {};
    std::array<std::uint64_t, fxbank::kFxSlots> fxPosted_ {};               // message thread
    std::array<std::atomic<std::uint64_t>, fxbank::kFxSlots> fxHandled_ {}; // audio thread writes
    // RING spares, as for the instances; resent sooner (a spare that a type change made useless is not adopted).
    static constexpr std::uint64_t kSpareResendBlocks = 64;
    std::array<FxSent, fxbank::kInsertSlots> spareSent_ {};
    bool sendSpare(int slot, int type);

    static_assert(std::atomic<midi_rt::TrackPad>::is_always_lock_free);
    std::atomic<midi_rt::TrackPad> trackPad_ {};
    std::atomic<std::uint64_t> block_ {0}, drainedBlock_ {0};
    std::atomic<std::uint64_t> dropped_ {0}, applied_ {0}, deferred_ {0}, ignored_ {0};
    std::atomic<std::int64_t> countedFrom_ {-1}; // the audio thread writes these four
    std::atomic<std::uint32_t> mostInOneBlock_ {0};
    std::atomic<std::uint64_t> mostAtBlock_ {0};
    std::atomic<std::uint64_t> blocksAtLimit_ {0};
    void drainMessages(Engine& e) noexcept;
    void countTaken(int taken) noexcept;
};
} // namespace engine::bridge
