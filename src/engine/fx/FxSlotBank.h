// FxSlotBank — the insert and bus FX slots of one engine (spec 02-features/effects/README.md FX-002…012, effect-shell.md,
// parameters.md FX-056/076…094): 16 tracks × {FX1, FX2} inserts in series, the Send FX on the send bus (output =
// return, no dry path, FX-003) and the Master FX on the main bus. Every slot holds one instance of every type its kind
// lists (fx/EffectRegistryOrder.h engineTypes), built and prepared on the message thread (FX-005).
//
// Parameter state per slot and type: stored[k] (the model's value) and, for the slot's pending type, effective[k]
// (stored, or a step lock until the next trigger, FX-079…081), plus an LFO amount per k (FX-084:
// clamp(effective + amount, 0, 1)). Every write reaches the effect at the block start it is applied in (FX-056/076).
//
// Lock end modes (after tristantinus's SP-16 APP): a STEP lock ends at the track's next step without a lock of that
// knob; a LATCH lock (FxStepLocks::hold) stays through unlocked steps until the next lock of the knob or
// releaseLatches() (the engine: transport start or stop, another pattern or scene). A lock that ends glides back to
// the stored value over kGlideBlocks blocks on a continuous knob (a free grid of more than 8 steps and no SYNC form,
// read from the knob sets at build()) and jumps on the others; a new lock jumps. The glide steps once per block.
// A RING lock (FxStepLocks::ring) ends like a STEP lock on the live path, but the effect's tail keeps ringing with the
// locked values: the processor hands its running instance to the tail and runs on with a spare (fx/FxProcessor.h
// "RING"). A RING lock that plays asks for the spare (the bridge makes it, adoptSpare() hands it over); without one
// the lock ends as STEP. PLUGIN and the analog filter controller have no RING (their locks end as STEP).
//
// v2: the bank takes typed controls (slot, type index, internal knob k) instead of v1's ParamSpec route table; the
// model → slot translation is engine/fx/FxModel.h (EffectType ↔ effect id, knob page order → k, the options).
//
// PLUGIN slots (plan §10.2): each slot keeps the hosted effect of the current scene (setPlugin, from the engine's
// per-scene table) and gives it to its PLUGIN instance whenever it holds one (built, or adopted on demand).
//
// Per 64-frame block (the engine's fx stage):
//     auto ctx = bank.beginBlock(processContext, startedThisBlock); // FX-089 restart, FX-002 MIDI disable
//     b.activeTracks |= bank.claimTailTracks(b);                    // silent tracks whose inserts still ring
//     bank.fillHooks(hooks);                                        // idle slots → null hooks
//     mixer.process(b, hooks);                                      // insert[t] / sendFx / masterFx once per block
//     bank.publish(feed);                                           // once per period
// Budget (tests/bench/bench_fx_bank.cpp): idle slot ≤ 25 cycles (all 34 idle ≤ 1 k); framework worst case (34
// running, HPF) ≤ 31 k cycles per block on the unit.
#pragma once

#include "base/rt/CaptureHub.h"
#include "dsp/Ramps.h"
#include "engine/BlockBuffers.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mix/Mixer.h"
#include "fx/FxMode.h"
#include "fx/FxProcessor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace fx
{
class EffectRegistry;
class HostedEffect;
namespace effects
{
class Plugin;
}
} // namespace fx

namespace engine::fxbank
{
class FxSlotBank
{
public:
    FxSlotBank();
    ~FxSlotBank();
    FxSlotBank(const FxSlotBank&) = delete;
    FxSlotBank& operator= (const FxSlotBank&) = delete;

    // Message thread. Builds every slot from the registry (types in engineTypes order with `enabledFlags`).
    void build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags = {},
               ::fx::Instances instances = ::fx::Instances::AllTypes);
    bool prepare(double sampleRate, int maxBlock); // message thread: allocates every effect's buffers

    // ---- control (audio thread, block start) ----
    void setType(int slot, int type) noexcept;                     // −1 = Off; effective := stored, locks off
    void setBypass(int slot, bool on) noexcept;                    // FX-044/046
    void setKnob(int slot, int type, int k, float v01) noexcept;   // the stored value (FX-006/081)
    void setOption(int slot, int type, int which, int v) noexcept; // the descriptor's options[which]
    void applyScene(const FxSlotState& scene) noexcept;            // FX-004/045, at the switch block
    void applyStepLocks(int track, const FxStepLocks&) noexcept;   // FX-079: locked, latched or stored value, every k
    // Whether applyStepLocks could do anything on the track: an insert slot is loaded (an empty one holds no lock state).
    // Most tracks play without effects, and every note asks.
    bool takesStepLocks(int track) const noexcept
    {
        int all = -1; // negative while every slot is
        for (int u = 0; u < kInsertUnits; ++u)
            all &= pendingType(insertSlot(track, u));
        return all >= 0;
    }
    int pendingType(int s) const noexcept { return pending_[static_cast<std::size_t>(s)]; } // slot(s).pending()
    void releaseLatches() noexcept;                                // every LATCH lock ends (gliding back)
    void setModulation(int track, int unit, int type, int k, float amount) noexcept; // FX-084
    void setFxMode(::fx::FxMode) noexcept;                                           // FX-008/009
    void setQuirkProfile(std::uint32_t mask) noexcept;                               // FX-052/053
    void setRestartLfosOnPlay(bool on) noexcept { restartLfos_ = on; }               // preference, default on (FX-089)
    void setMeteredSlot(int slot) noexcept;                                          // −1 = none
    void onTransportStart() noexcept;                                                // FX-089: retrigger the LFOs
    void silenceAndClear() noexcept;                                                 // FX-036: second STOP
    // Track exchange (Engine::exchangeTracks, current scene): tracks a and b swap their FX1 / FX2 processors with their
    // parameter, lock and modulation state and a PLUGIN insert's hosted effect, so both inserts play on (tails, type,
    // no fade). The metered slot stays.
    void exchangeInserts(int a, int b) noexcept;

    // ---- D7 instances (OnDemand; fx/FxProcessor.h) ----
    // Audio thread: a prepared instance for (slot, type); returns null when taken, else `e` to be freed off-thread.
    ::fx::EffectBase* adopt(int slot, int type, ::fx::EffectBase* e) noexcept
    {
        if (! validSlot(slot))
            return e;
        auto* rejected = this->slot(slot).adopt(type, e);
        if (rejected == nullptr)
            attachPlugin(slot); // a PLUGIN instance runs the slot's hosted effect
        return rejected;
    }
    // Audio thread: one released instance of any slot (null when none), to be freed off the audio thread.
    ::fx::EffectBase* takeReleased() noexcept;
    // Audio thread: a prepared instance of `type` as slot `slot`'s RING spare (its spareWanted()); null when taken, else
    // `e` to be freed off the audio thread.
    ::fx::EffectBase* adoptSpare(int slot, int type, ::fx::EffectBase* e) noexcept
    {
        return validSlot(slot) && slot < kInsertSlots ? this->slot(slot).adoptSpare(type, e) : e;
    }

    // ---- PLUGIN slots (fx/effects/Plugin.h, engine/fx/FxPlugin.h) ----
    // Audio thread: the hosted effect slot `s` runs while it holds PLUGIN (null = none: inserts and MASTER pass, SEND
    // returns silence). The one it replaces lets go of the audio thread in this call (HostedEffect::drop).
    void setPlugin(int s, ::fx::HostedEffect* node) noexcept;
    // Include bypassed and disabled plug-ins. They still belong on the caller's thread.
    std::uint32_t hostedInserts() const noexcept { return hostedInserts_; }
    ::fx::HostedEffect* plugin(int s) const noexcept
    {
        return validSlot(s) ? plugins_[static_cast<std::size_t>(s)] : nullptr;
    }
    // Message thread, before any setPlugin(): what the hosted effects hear the tracks through.
    void setTrackFeed(base::TrackFeed* feed) noexcept { feed_ = feed; }
    // Message thread, the engine stopped (teardown): forgets every hosted effect without calling it.
    void clearPlugins() noexcept;

    // ---- the stage API (audio thread) ----
    // The block's context (tempo, triggers, MIDI tracks: ctx.midiTrackMask disables the inserts of a MIDI track,
    // FX-002); startedThisBlock retriggers the LFO effects (FX-089).
    const ::fx::ProcessContext& beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept;
    // A settled controller has no audio or tail. Keep processing any other effect that is fading in or out.
    bool insertProcessesAudio(const ::fx::FxProcessor& p) const noexcept
    {
        if (p.idle())
            return false;
        return analogControlType_ < 0 || p.pending() != analogControlType_ || p.current() != analogControlType_;
    }
    bool insertIdle(int track) const noexcept
    {
        for (int unit = 0; unit < kInsertUnits; ++unit)
            if (insertProcessesAudio(slot(insertSlot(track, unit))))
                return false;
        return true;
    }
    bool insertRings(int track) const noexcept
    {
        for (int unit = 0; unit < kInsertUnits; ++unit)
        {
            const auto& p = slot(insertSlot(track, unit));
            // A hit on another track can wake a sleeping insert before its own voice starts, and the sound of a track
            // it listens to can wake a sleeping plug-in.
            const bool listens = ctx_.triggerMask != 0 || (hostedInserts_ >> track & 1u) != 0;
            if (insertProcessesAudio(p) && (! p.asleep() || (listens && p.needsSilentInput(ctx_))))
                return true;
        }
        return false;
    }
    void setSleepWhenSilent(bool on) noexcept
    {
        for (auto& p : owned_)
            if (p)
                p->setSleepWhenSilent(on);
    }
    void setRestLevel(float level) noexcept // FxProcessor::setRestLevel. Audio thread, from the next block
    {
        for (auto& p : owned_)
            if (p)
                p->setRestLevel(level);
    }
    bool sendIdle() const noexcept { return busIdle(base::kSendFxSlots); }
    bool masterIdle() const noexcept { return busIdle(base::kMasterFxSlots); }
    // The MASTER FX's own delay in frames (a look-ahead: COMPRESSOR's LOOK AHEAD, a plug-in's reported latency): every
    // running, unbypassed master slot's, summed. Audio thread (SamplingStage's RESAMPLE latency).
    int masterLatency() const noexcept { return busLatency(base::kMasterFxSlots); }
    // The same of a track's insert FX (SamplingStage's track SOURCE).
    int insertLatency(int track) const noexcept
    {
        int frames = 0;
        for (int unit = 0; unit < kInsertUnits; ++unit)
            if (const auto& p = slot(insertSlot(track, unit)); ! p.idle() && ! p.bypassed())
                frames += p.latencySamples();
        return frames;
    }
    void skipSilentInserts(int track) noexcept
    {
        for (int unit = 0; unit < kInsertUnits; ++unit)
            slot(insertSlot(track, unit)).skipSilentBlock();
    }
    void setInsertOrder(int track, const base::InsertOrder& order) noexcept
    {
        insertOrder_[static_cast<std::size_t>(track)] = order;
    }
    void processInsert(int track, float* l, float* r) noexcept
    {
        for (const int unit : insertOrder_[static_cast<std::size_t>(track)])
        {
            const int s = insertSlot(track, unit);
            auto& processor = slot(s);
            if (insertProcessesAudio(processor))
            {
                if (s == metered_)
                    captureEq(processor, l, r);
                processor.process(l, r, ctx_);
            }
        }
    }
    // SEND's and MASTER's devices run in these orders. A step there would be in the whole mix, so a bus that sounds
    // fades out, changes over and fades in again (about 3 ms each way); an idle one changes at once. Each device's
    // input fades with it: a delay or reverb would record the step and play it back in its echo.
    void setBusOrder(const base::SendOrder& send, const base::MasterOrder& master) noexcept
    {
        reorder(send_, base::inOrder(base::kSendFxSlots, send));
        reorder(master_, base::inOrder(base::kMasterFxSlots, master));
    }
    bool processSend(float* l, float* r) noexcept { return processBus(send_, l, r); }
    void processMaster(float* l, float* r) noexcept { processBus<true>(master_, l, r); }
    // Only the metered dynamic EQ writes this ring. Readers take a short window on the UI thread.
    const base::capture::CaptureRing& eqInput() const noexcept { return eqInput_; }
    void publish(FxMeterFeed&) noexcept;
    // Track `track`'s inserts as heard (FxInsertLive): once per period for the GUI's knob markers; −1 = none.
    void publishInserts(int track, FxInsertLive&) const noexcept;
    AnalogFilterControls analogFilterControls() const noexcept;

    // ---- the mixer seams (engine/mix/Mixer.h Hooks) ----
    const ::fx::ProcessContext& context() const noexcept { return ctx_; }
    // Idle slots get null hooks (Send null = Send FX Off = silent return, which is what an idle Send produces).
    // Return the number of active track inserts for this block's time-stretch budget.
    int fillHooks(mix::Hooks& h) noexcept;
    // Tracks not in `b.activeTracks` whose inserts are not idle (delay/reverb tails): their buffers are cleared so the
    // insert runs from silence; the caller ORs the result into b.activeTracks.
    std::uint32_t claimTailTracks(BlockBuffers& b) noexcept;

    // ---- inspection (tests, UI through the feed, the translator at set-up) ----
    // Any thread: the processor slot `s` runs now. A track exchange (exchangeInserts) moves processors between slots
    // on the audio thread while the message thread reads the instance bookkeeping (EngineBridge::prefetchFx): the
    // table is atomic, and what the message thread reads of a processor is fixed after prepare or atomic itself.
    ::fx::FxProcessor& slot(int s) noexcept { return *slots_[static_cast<std::size_t>(s)].load(std::memory_order_relaxed); }
    const ::fx::FxProcessor& slot(int s) const noexcept
    {
        return *slots_[static_cast<std::size_t>(s)].load(std::memory_order_relaxed);
    }
    std::span<const ::fx::EffectDescriptor* const> types(::fx::SlotKind) const noexcept;
    float stored(int s, int type, int k) const noexcept;
    float effective(int s, int k) const noexcept { return state_[static_cast<std::size_t>(s)].effective[k]; }
    std::uint8_t lockMask(int s) const noexcept { return state_[static_cast<std::size_t>(s)].lockMask; }
    std::uint8_t latchMask(int s) const noexcept { return state_[static_cast<std::size_t>(s)].latchMask; }
    std::uint8_t glideMask(int s) const noexcept { return state_[static_cast<std::size_t>(s)].glideMask; }
    static constexpr int kGlideBlocks = 8; // a lock's return glide: 512 frames, about 11 ms at 48 kHz (our choice)
    ::fx::FxMode fxMode() const noexcept { return mode_; }
    static ::fx::SlotKind kindOf(int s) noexcept
    {
        return s < kInsertSlots ? ::fx::SlotKind::Insert
                                : (base::isFxSend(busAddress(s)) ? ::fx::SlotKind::Send : ::fx::SlotKind::Master);
    }

private:
    struct SlotParams
    {
        std::vector<float> stored;         // [type][kEffectPage], further pages stay in the shell
        float effective[base::kEffectKnobs]{};   // of the pending type
        float amount[base::kKnobs]{};      // LFO
        std::uint8_t lockMask = 0, modMask = 0;
        std::int8_t modType = -1;
        std::uint8_t latchMask = 0, glideMask = 0;  // knobs held by a LATCH lock / gliding back to effective
        std::uint8_t ringMask = 0;                  // knobs locked by a RING lock on the last step
        std::uint8_t glideLeft[base::kKnobs]{};     // blocks of the glide left
        float glideFrom[base::kKnobs]{};            // the value the glide started from
    };
    // What knob k of `type` gives the effect now: effective (or the glide's value) plus the modulation (FX-084).
    static float heard(const SlotParams&, int type, int k) noexcept;
    void push(int s, int type, int k) noexcept; // effective (or the glide's value) + modulation of k → the effect
    void endLocks(int s, int type, std::uint8_t ended) noexcept; // those knobs back to stored, gliding where they may
    void stopGlides(int s) noexcept;
    void tickGlides() noexcept;                 // one block of every running glide
    ::fx::effects::Plugin* pluginEffect(int s) const noexcept; // the slot's PLUGIN instance (null: none held)
    void selectAnalogController() noexcept;
    void attachPlugin(int s) noexcept;                         // gives it plugins_[s]
    void giveTracks(int s) noexcept; // plugins_[s] learns which track it is on
    void retype(int s, int type) noexcept;      // a type change: effective := stored of the new type, locks off
    static bool validSlot(int s) noexcept { return s >= 0 && s < kFxSlots; }
    bool ringable(int type) const noexcept { return type != pluginType_[0] && type != analogControlType_; }

    class Hook final : public mix::BusInsert
    {
    public:
        void process(float* l, float* r) noexcept override;
        FxSlotBank* bank = nullptr;
        int which = 0; // track 0…15, kSendSlot, kMasterSlot
    };

    // Contiguous slot status for the mixer and UI. Reads occur outside the parallel render.
    std::array<bool, kFxSlots> running_ {};
    std::array<std::int8_t, kFxSlots> current_ {}, pending_ {};
    std::atomic<bool> released_ {false}; // a slot has put an instance in its outbox since all were found empty
    std::array<std::unique_ptr<::fx::FxProcessor>, kFxSlots> owned_{}; // fixed: the processors live as long as the bank
    std::array<std::atomic<::fx::FxProcessor*>, kFxSlots> slots_{};     // which one each slot runs (exchangeInserts)
    static constexpr int kBusHooks = 2; // SEND and MASTER
    std::array<Hook, base::kTracks + kBusHooks> hooks_{};
    bool busIdle(std::span<const base::FxSlot> addresses) const noexcept
    {
        for (const auto address : addresses)
            if (! slot(busSlot(address)).idle())
                return false;
        return true;
    }
    int busLatency(std::span<const base::FxSlot> addresses) const noexcept
    {
        int frames = 0;
        for (const auto address : addresses)
            if (const auto& p = slot(busSlot(address)); ! p.idle() && ! p.bypassed())
                frames += p.latencySamples();
        return frames;
    }
    // A bus's slots in the order they run and in the order asked for. The two differ only while the dip closes: every
    // device runs once per block, so two orders cannot be crossfaded.
    template <std::size_t N>
    struct BusChain
    {
        std::array<base::FxSlot, N> running, wanted;
        dsp::MuteSmoother dip;
        std::array<float, base::kBlockFrames> gain; // of the dip over this block
    };
    template <std::size_t N>
    void setOrder(BusChain<N>& bus, const std::array<base::FxSlot, N>& order) noexcept // at once, without the dip
    {
        bus.running = bus.wanted = order;
        bus.dip.prepare(dipSamples_, false);
    }
    template <std::size_t N>
    void reorder(BusChain<N>& bus, const std::array<base::FxSlot, N>& order) noexcept
    {
        if (busIdle(order))
        {
            setOrder(bus, order);
            return;
        }
        bus.wanted = order;
        bus.dip.setMuted(bus.wanted != bus.running);
    }
    // The dip's next block of gains, flat where the fade starts and ends: the fades of the devices' inputs multiply
    // along the chain, and straight ones would add up to a steep one that clicks itself.
    template <std::size_t N>
    static void advanceDip(BusChain<N>& bus) noexcept
    {
        bus.gain.fill(1.0f);
        auto right = bus.gain;
        bus.dip.process(bus.gain.data(), right.data(), base::kBlockFrames);
        for (auto& g : bus.gain)
            g *= g * (3.0f - 2.0f * g);
    }
    template <bool Master = false, std::size_t N>
    bool processBus(BusChain<N>& bus, float* l, float* r) noexcept
    {
        bool active = false;
        const bool dipping = bus.dip.state() != dsp::MuteSmoother::Open;
        if (dipping)
            advanceDip(bus);
        const auto fade = [&bus, l, r]() noexcept {
            for (std::size_t i = 0; i < bus.gain.size(); ++i)
            {
                l[i] *= bus.gain[i];
                r[i] *= bus.gain[i];
            }
        };
        for (const auto address : bus.running)
        {
            const int s = busSlot(address);
            auto& p = slot(s);
            if (! p.idle())
            {
                // Reorder through dry on the master. Fade each input too
                // so a delay cannot record a step when its neighbours change.
                if constexpr (Master)
                    if (dipping)
                    {
                        std::array<float, base::kBlockFrames> dryL, dryR;
                        std::copy_n(l, base::kBlockFrames, dryL.begin());
                        std::copy_n(r, base::kBlockFrames, dryR.begin());
                        fade();
                        if (s == metered_)
                            captureEq(p, l, r);
                        active |= p.process(l, r, ctx_);
                        for (std::size_t i = 0; i < bus.gain.size(); ++i)
                        {
                            const float wet = bus.gain[i];
                            const float dry = 1.0f - wet * wet; // input already faded
                            l[i] = wet * l[i] + dry * dryL[i];
                            r[i] = wet * r[i] + dry * dryR[i];
                        }
                        continue;
                    }
                if (dipping)
                    fade();
                if (s == metered_)
                    captureEq(p, l, r);
                active |= p.process(l, r, ctx_);
            }
        }
        if (dipping)
        {
            if constexpr (! Master)
                fade();
            if (bus.dip.state() == dsp::MuteSmoother::Closed)
            {
                bus.running = bus.wanted;
                bus.dip.setMuted(false);
            }
        }
        return active;
    }
    int dipSamples_ = 1;
    BusChain<base::kSendFxSlots.size()> send_ {base::kSendFxSlots, base::kSendFxSlots, {}, {}};
    BusChain<base::kMasterFxSlots.size()> master_ {base::kMasterFxSlots, base::kMasterFxSlots, {}, {}};
    ::fx::ProcessContext ctx_{44100.0, 120.0, false, 0u, {}, 0};
    std::array<SlotParams, kFxSlots> state_{};
    std::array<::fx::HostedEffect*, kFxSlots> plugins_{};
    std::uint32_t hostedInserts_ = 0;
    base::TrackFeed* feed_ = nullptr;
    void refreshHostedInserts(int track) noexcept;
    std::array<std::int8_t, 3> pluginType_{-1, -1, -1}; // PLUGIN's type index per slot kind (Insert, Send, Master)
    std::vector<const ::fx::EffectDescriptor*> insertTypes_, sendTypes_, masterTypes_;
    std::vector<std::uint8_t> insertGlide_;     // per insert type: the knobs whose lock ends glide (build())
    static constexpr std::size_t kGlideWordBits = 64;
    std::array<std::uint64_t, (kInsertSlots + kGlideWordBits - 1) / kGlideWordBits> gliding_ {};
    std::array<base::InsertOrder, base::kTracks> insertOrder_ = FxSlotState{}.insertOrder;
    bool isGliding(int s) const noexcept
    {
        return (gliding_[static_cast<std::size_t>(s) / kGlideWordBits] &
                (std::uint64_t{1} << (static_cast<std::size_t>(s) % kGlideWordBits))) != 0;
    }
    void setGliding(int s, bool on) noexcept
    {
        auto& word = gliding_[static_cast<std::size_t>(s) / kGlideWordBits];
        const auto bit = std::uint64_t{1} << (static_cast<std::size_t>(s) % kGlideWordBits);
        if (on)
            word |= bit;
        else
            word &= ~bit;
    }
    int analogControlType_ = -1;
    int analogControllerSlot_ = -1;
    ::fx::FxMode mode_ = ::fx::FxMode::Both;
    std::uint16_t midiMask_ = 0;
    std::array<std::uint64_t, base::kTracks> flashUntil_ {};
    std::uint64_t flashBlocks_ = 0;
    std::uint64_t blockIndex_ = 0;
    int metered_ = -1;
    base::capture::CaptureRing eqInput_;
    void captureEq(const ::fx::FxProcessor& p, const float* l, const float* r) noexcept
    {
        const auto* d = p.descriptor(p.pending());
        if (d && d->id == "dynamiceq")
            eqInput_.write(l, r, base::kBlockFrames);
    }
    bool restartLfos_ = true;
};
} // namespace engine::fxbank
