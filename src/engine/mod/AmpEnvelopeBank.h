// The AHR amp envelopes of the 16 tracks (spec 02-features/amp-envelope.md ENV-001…011). Each track's lane lives in
// its own 64-byte-aligned struct so parallel fork-join track renders never false-share cache lines.
// One AmpEnvelopeBank lives in the engine next to the track sources; the SampleInstrument stage drives it per block:
//
//   message thread  bank.prepare(sampleRate)                              tables + reset (libm here only)
//   audio thread    FIFO drain:   applyParam(params[scene][t], field, v); bank.setParams(t, params[scene][t], ctx.bpm)
//                   router:       bank.trigger(event, gate)  for every NoteEvent of track event.track, in frame order
//                                 (On / Half / LockOnly / Off / Choke / AllOff; gate = pad in GATE mode, false for
//                                 sequencer steps, TRK-011); an Off releases only the note its noteId names (a late
//                                 Off never cuts a newer note), AllOff releases whatever plays; the expression kinds
//                                 are ignored; bank.release(t, frame) = gate off of any note; bank.kill(t, frame)
//                   track source: voice.render(l, r) → bank.process(t, l, r)  (one block, in place)
//                                 bank.finished(t) → stop the voice (and leave the track inactive)
//                                 the voice ended on its own (non-looping sample end) → bank.reset(t): HOLD = INF,
//                                 RELEASE = INF and bypass never finish by themselves ("the voice ends with the sample")
//                   Thru tracks:  bank.setThru(t, true): no envelope; process() is then a no-op
//
// Events are sample-accurate: trigger()/release()/kill() of a block are queued per track (≤ kMaxEvents) and applied
// at their frame inside the next process(); before that frame the previous state continues. As on stock 1.60 (measured
// with a steady tone), every hit fades in from silence: a FULL and each of its repeats, whatever Retrigger says, and a
// HALF with Retrigger on (ENV-007). None of them clicks: the voice fades the old note out on its own tail, and a HALF,
// which goes on with the sounding sample, closes it over 1 ms first. A HALF without an ATTACK and a HALF's repeats
// (stock has none) go from the current level to the peak, a note under BYPASS stays at full level, and a live loop's
// pass keeps its level (it fades in too in the SP16 profile). A hit that a choke cancels restarts nothing (dropHits).
// HOLD counts from the trigger and includes the attack, but the attack always reaches the peak: the release starts at
// the later of the two ends, so HOLD 0 releases from the peak as soon as the attack is done (ENV-002; stock 1.60
// measured with generated tones: ATTACK 250 ms with HOLD 125 ms releases at 250 ms from the peak; HOLD 0 notes in a row
// each return to the peak).
//
// Gain curves (ENV-004): LINEAR = straight ramps; CURVE = attack g = P − (P − g0)·(1 − n/N)³, the curve stock 1.60
// plays (measured with a steady tone), release g = L·ρ^n reaching −80 dB at the release time then cut (the SP16 profile:
// L·(1 − n/N)³, as stock). Each segment's last sample lands exactly on its target. Per block a track costs one gain fill
// per segment run (vector: 4 lanes; a release is seeded {g0ρ, g0ρ², g0ρ³, g0ρ⁴} and stepped by ρ⁴, linear and cubic runs
// are index-based) and one stereo multiply; a constant segment (hold, sustain, idle, bypass) costs one scalar multiply
// or nothing at unity. Geometric state is carried in double between runs (ρ^m by binary powering, no libm), so 32 s
// curves keep their closed form within 1e-5.
//
// Details of our own: a running segment keeps its coefficients when a parameter changes (the change
// applies from the next segment or trigger), except BYPASS, which a sounding note follows at once (setParams: on → the
// 2 ms ramp to unity; off → the segment the note is in now, the peak for what is left of its HOLD, else its release
// from the current level; a released GATE note, a kill and a bypass fade-out finish as they are); release lengths
// have a 32-frame floor (RELEASE 0 included); an attack that starts from a level has the same floor; a release
// from level 0 ends at once; HALF on an idle track does nothing; LockOnly / non-restarting HALF update only the RELEASE
// lock of a running envelope.
//
// Modulation (the mod matrix's destinations env.velocity / attack / hold / release, via setModulation): applied on top of the
// stored or locked value where the field is read — VELOCITY, ATTACK, HOLD at a restart, RELEASE when the release
// starts — so an LFO or a touch strip USER item also acts on a step that locks the field (FX-084: "base is the
// stored or locked value"); setParams keeps the stored values unmodulated.
//
// 2000 MODE (setMode2000, the project switch; docs/2000-mode.md): a SAMPLE note that brings a Mode2000Note (trigger's
// third argument, SampleInstrument) plays VMPC2000XL's MPC2000XL envelope instead (Mode2000AmpEnvelope.h, GPL-3.0):
// ATTACK and RELEASE are its 0–100 ATTACK and DECAY, HOLD INFINITY its END decay mode and a finite HOLD its START mode
// (SYNC and stock timing do not apply), VELOCITY its linear 0–100 LEVEL. When VELOCITY SENSITIVE is on, the
// note velocity changes the attack and level by the two 2000 depths. Its stages show as Attack, Hold (at its level), Release (decay and
// shutdown) and Idle. The extra DECAY / SUSTAIN are inactive. BYPASS plays full level while the 2000 envelope
// keeps time underneath (keepMode2000Time), and BYPASS off fades back into it where it is (enterMode2000). A new note
// starts from 0; a restart of a sounding note fades from its level into the new envelope over kDeclickFrames, except a
// HALF restart to a higher level, which continues from it, as do a ratchet's repeat with RETRIGGER off and a live
// loop's pass (Event::fromLevel). A held note's blocks take the constant path (constantBlock). Other sources' notes,
// and every note with 2000 MODE OFF, play the AHR envelope above.
#pragma once

#include "base/Compiler.h"
#include "engine/Block.h"
#include "engine/mod/AmpEnvelopeKernels.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/mod/AmpEnvelopeTables.h"
#include "engine/mod/Mode2000AmpEnvelope.h"
#include "engine/mod/ModValue.h"
#include "engine/notes/NoteEvent.h"

#include <array>
#include <cstdint>
#include <utility>

namespace engine::mod
{
enum class AmpEnvStage : std::uint8_t
{
    Idle,      // silent, finished
    Attack,    // to the peak: from 0, a HALF's fall to 0 first, or from the level it goes on from
    Hold,      // at the peak until HOLD after the trigger, if the attack ended first (INFINITY: until gate release /
               // the sample ends)
    Release,   // → 0 (RELEASE = INFINITY: stays at the level reached, never finishes)
    Kill,      // 64-frame de-click to 0 (choke, panic, Stop)
    BypassIn,  // ENV-009: 2 ms ramp to 1
    Bypass,    // gain 1 while the voice plays
    BypassOut, // 2 ms ramp to 0 (GATE release while bypassed)
    Thru       // Thru track: no envelope at all, process() is a no-op
};

template <int N> class AmpEnvelopeLanes
{
public:
    static_assert(N >= 1 && N <= 64);
    static constexpr int kLanes = N;
    static constexpr int kFrames = kBlockFrames;
    static constexpr int kMaxEvents = 8; // per track and block; a full queue keeps the latest events

    void prepare(double sampleRate) noexcept; // message thread: tables + every lane idle with ENV-011 defaults
    void setTempo(double bpm) noexcept;       // sync lengths; recomputes only when bpm changed (≤ once per block)
    void setParams(int lane, const AmpEnvParams&, double bpm) noexcept;
    const AmpEnvParams& params(int lane) const noexcept { return lanes_[static_cast<std::size_t>(lane)].base; }
    // The matrix modulates the four original envelope controls plus DECAY / SUSTAIN. Null restores the base.
    void setModulation(int lane, AmpEnvField field, const ModValue* v) noexcept;
    // The index `field` plays at for a stored or locked `index` (the modulation applied; tests).
    int modulated(int lane, AmpEnvField field, int index) const noexcept;
    // A full sequencer step locked to zero on a stock-format envelope is silent (SampleInstrument fades into it).
    bool stockZeroLock(int lane) const noexcept;
    bool stockTiming(int lane) const noexcept { return params(lane).stockTiming || stockProfile(); }
    void setStockPlayback(bool on) noexcept { stockPlayback_ = on; }
    void setThru(int lane, bool thru) noexcept;
    void useScalarKernels(bool scalar) noexcept; // tests: the scalar references instead of the vector kernels

    // Queue an event of this block (lane = event.track). `m2k`: a SAMPLE note's length and pitch for 2000 MODE.
    struct TriggerPitch
    {
        float track = 0, note = 0; // locked track cents and the note's own transposition
        model::StretchMode stretch = model::StretchMode::Off;
        unsigned sampleStart = 0; // links an On event to its queued sample start, zero for Half
    };
    void trigger(const notes::NoteEvent&, bool gate, const Mode2000Note* m2k = nullptr, TriggerPitch pitch = {}) noexcept;
    // The router queues notes before this block's motion, modulation and tempo reach the voice.
    // Resolve each start once, after those updates. Never retime an already sounding envelope.
    template <class Resolve> void resolve2000Notes(int lane, Resolve resolve) noexcept
    {
        auto& l = lanes_[static_cast<std::size_t>(lane)];
        for (std::size_t i = 0; i < l.events; ++i)
        {
            auto& e = l.queue[i];
            if (e.m2k)
                resolve(e.note, e.pitch);
        }
    }
    void setMode2000(bool on) noexcept { mode2000_ = on; } // from the next note on
    bool mode2000() const noexcept { return mode2000_; }
    void release(int lane, int frame) noexcept;
    void kill(int lane, int frame) noexcept;
    // A choke or stop at `frame` cancelled the queued hits up to it: they must not restart the envelope of the note
    // that is fading out. (2000 MODE's stay: they go on from its level.)
    void dropHits(int lane, int frame) noexcept;
    void reset(int lane) noexcept; // immediately idle, pending events dropped (no ramp: the voice is already gone)

    float currentGain(int lane) const noexcept
    {
        const auto& l = lanes_[static_cast<std::size_t>(lane)];
        return l.level * l.decayGain;
    }
    bool finished(int lane) const noexcept;
    AmpEnvStage stage(int lane) const noexcept
    {
        return static_cast<AmpEnvStage>(lanes_[static_cast<std::size_t>(lane)].stage);
    }

    // One block: writes the 64 gains (advancing the envelope), or multiplies l and r in place by them.
    void renderGain(int lane, float* gain) noexcept;
    void process(int lane, float* l, float* r) noexcept;
    // Consume a held block for a caller that applies the gain itself. On failure nothing advances.
    bool takeConstantGain(int lane, float& gain) noexcept;
    std::int32_t noteId(int lane) const noexcept { return lanes_[static_cast<std::size_t>(lane)].noteId; }
    // Track exchange (Engine::exchangeTracks): lanes a and b swap everything, segment state, parameters,
    // modulation and queued events, so each envelope goes on where it was on the other lane.
    void exchangeLanes(int a, int b) noexcept
    {
        if (a < 0 || a >= N || b < 0 || b >= N || a == b)
            return;
        std::swap(lanes_[static_cast<std::size_t>(a)], lanes_[static_cast<std::size_t>(b)]);
    }

private:
    enum Shape : std::uint8_t
    {
        Const,
        Linear,
        LinearRelease,
        Cubic,       // the SP16 profile's CURVE attack and release
        CubicAttack, // DRIFT's CURVE attack: the same curve through the kernel; Lane::d = 1 / its length
        Geo,
        M2k // 2000 MODE: Lane::m2k renders every frame, scaled by Lane::a
    };
    enum EventType : std::uint8_t
    {
        EvTrigger,
        EvRelease,
        EvKill
    };
    struct Event
    {
        std::uint8_t frame = 0, type = EvTrigger, velocity = 127;
        notes::NoteKind kind = notes::NoteKind::On;
        notes::NoteSource source = notes::NoteSource::Pad;
        bool gate = false;
        std::int32_t noteId = notes::kNoNote; // EvTrigger: the note started; EvRelease: the note released (kNoNote = any)
        std::int16_t lockVelocity = -1, lockAttack = -1, lockHold = -1, lockRelease = -1; // −1 = not locked
        std::int16_t lockDecay = -1, lockSustain = -1;
        bool m2k = false; // a SAMPLE note with its Mode2000Note
        bool fromLevel = false; // start from the lane's level (a live loop's pass; 2000 MODE: also a ratchet)
        Mode2000Note note {};
        TriggerPitch pitch {};
    };

    void enqueue(int lane, const Event&) noexcept;
    void applyEvent(int lane, const Event&) noexcept;
    void restart(int lane, const Event&) noexcept;
    void renderRun(int lane, float* g, int n) noexcept;
    void updateDecay(int lane) noexcept;
    bool decayMoving(int lane) const noexcept;
    bool constantBlock(int lane, float& value) const noexcept;
    void advanceConstant(int lane, int n) noexcept;
    void enterNext(int lane) noexcept;
    void settle(int lane) noexcept;
    void setConst(int lane, AmpEnvStage, float value, std::int32_t frames) noexcept;
    void setLinear(int lane, AmpEnvStage, float from, float to, std::int32_t frames) noexcept;
    void setGeo(int lane, AmpEnvStage, float asymptote, double term, double rho, float target, std::int32_t frames,
                bool snap) noexcept;
    void startAttack(int lane, float peak, std::int32_t attack, std::int32_t holdEnd) noexcept; // lengths in frames
    void startRelease(int lane) noexcept;
    void bypassChanged(int lane) noexcept;
    float configureMode2000(int lane, const Event&, int velIndex) noexcept; // the note's 2000 envelope; its knob gain
    void startMode2000(int lane, const Event&, int velIndex) noexcept;
    void enterMode2000(int lane, float from, std::int32_t fadeFrames) noexcept; // shape M2k, faded in from `from`
    void syncMode2000(int lane) noexcept; // Lane::stage from the 2000 envelope's stage; Idle once it is complete
    void keepMode2000Time(int lane, int n) noexcept; // under BYPASS: the 2000 envelope advances n frames, unheard

    static constexpr std::size_t kModFields = static_cast<std::size_t>(AmpEnvField::Sustain) + 1;

    struct alignas(kCacheLine) Lane
    {
        std::uint8_t stage = 0, shape = 0;
        bool snap = false, gated = false;
        bool closing = false; // a HALF restart's 1 ms to silence; nextAttack follows (any other segment clears it)
        std::uint8_t events = 0, modMask = 0; // bit f = field f is modulated
        bool gateNote = false;
        // 2000 MODE: the note plays the 2000 envelope (Lane::m2k, which keeps time while BYPASS is on), and the frames
        // left of the fade from m2kFrom into it (a restart that would step down, BYPASS off).
        bool m2kNote = false;
        std::int32_t m2kFade = 0, m2kFadeLen = 0;
        float m2kFrom = 0.0f;
        float a = 0.0f, d = 0.0f, target = 0.0f, level = 0.0f, peak = 0.0f;
        float decayGain = 0.0f, decayFactor = 0.0f, sustainGain = 0.0f;
        std::int32_t pos = 0, len = 0, holdAfter = 0;
        // Since the last restart, for a live BYPASS off: frames (block-exact, saturating), HOLD end (never before the
        // attack's end; kInfinite = INF),
        // the note's gate mode (gated is cleared by the release).
        std::int32_t age = 0, holdEnd = 0;
        std::int32_t noteId = 0; // the sounding note's id (an Off of another id is ignored)
        std::int16_t lockedRelease = 0, lockedDecay = 0, lockedSustain = 0;
        double term = 0.0;
        std::array<double, 7> rhoPow {}; // ρ^(2^b), b = 0…6 (runs are ≤ 64 = 2^6 frames)
        std::int32_t nextAttack = 0; // frames
        // Parameters and the queued events of this block.
        AmpEnvParams base {};
        std::array<ModValue, kModFields> mod {}; // Velocity, Attack, Hold, Release, Decay, Sustain
        std::array<Event, kMaxEvents> queue {};
        Mode2000AmpEnvelope m2k {}; // shape M2k
    };

    AmpEnvTables tables_ {};
    const envk::KernelSet* k_ = &envk::vectorKernels();
    std::array<float, 128> peakGain_ {}; // dsp::GainLaw::gain(i), copied in prepare()
    std::array<float, 128> decayFactors_ {};
    std::array<float, Mode2000AmpEnvelope::kShutdownCurveFrames> m2kShutdown_ {}; // prepare(): its shutdown curve
    int m2kShutdownFrames_ = 0;
    bool stockProfile() const noexcept { return stockPlayback_ && ! mode2000_; }
    bool mode2000_ = false, stockPlayback_ = false;
    std::array<Lane, N> lanes_ {};
};

using AmpEnvelopeBank = AmpEnvelopeLanes<kTracks>;

extern template class AmpEnvelopeLanes<1>;
extern template class AmpEnvelopeLanes<kTracks>;
} // namespace engine::mod
